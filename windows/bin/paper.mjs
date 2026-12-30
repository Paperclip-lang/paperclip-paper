import { spawnSync } from "node:child_process";
import { closeSync, copyFileSync, existsSync, mkdirSync, mkdtempSync, openSync, readSync,
  realpathSync, renameSync, rmSync, statSync } from "node:fs";
import { basename, dirname, extname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { assertTarget, buildDirectory, compilerRun, execute, executableSuffix,
  linuxTarget, nativeTarget, run, windowsTarget } from "./host.mjs";
import { bundledWindowsOpenSsl, staticOpenSsl } from "./openssl.mjs";

const root = fileURLToPath(new URL("../", import.meta.url));
const compilerTarget = process.env.PAPER_WINDOWS_RUNNER ? windowsTarget : nativeTarget;
const clang = process.env.PAPER_CLANG || "clang";
const usage = [
  "Usage",
  "  paper check <source.paper>",
  "  paper run <source.paper> [-O0|-O2] [-- arguments...]",
  "  paper build <source.paper> [-O0|-O2] [--emit native|c|llvm-ir|llvm-bc] [-o output] [--target triple]",
  "  paper emit-ir <source.paper> [--stage hir|mir|c|llvm] [-O0|-O2] [--target triple]",
].join("\n");

function options(args) {
  const [command, filename, ...flags] = args;
  if (!["check", "run", "build", "emit-ir"].includes(command)) throw new Error("unknown command " + command);
  const source = filename && existsSync(filename) ? realpathSync(filename) : "";
  if (extname(source) !== ".paper" || !statSync(source).isFile()) {
    throw new Error("expected a .paper file");
  }
  const opts = { command, source, target: compilerTarget, opt: "-O0", format: "native", stage: "llvm", args: [] };
  while (flags.length) {
    const flag = flags.shift();
    if (flag === "--" && command === "run") {
      opts.args = flags;
      break;
    }
    if (flag === "-O0" || flag === "-O2") opts.opt = flag;
    else if (flag === "-o" && command === "build" && flags.length) opts.output = resolve(flags.shift());
    else if (flag === "--emit" && command === "build" && flags.length) opts.format = flags.shift();
    else if (flag === "--stage" && command === "emit-ir" && flags.length) opts.stage = flags.shift();
    else if (flag === "--target" && (command === "build" || command === "emit-ir") && flags.length) opts.target = assertTarget(flags.shift());
    else throw new Error("unknown option " + flag);
  }
  if (!["native", "c", "llvm-ir", "llvm-bc"].includes(opts.format)) throw new Error("unsupported format " + opts.format);
  if (!["hir", "mir", "c", "llvm"].includes(opts.stage)) throw new Error("unsupported IR stage " + opts.stage);
  return opts;
}

function openSslArguments(target) {
  const configured = process.env.PAPER_OPENSSL_ROOT;
  const windows = target === windowsTarget;
  if (configured || windows) {
    const installation = configured
      ? staticOpenSsl(resolve(configured))
      : staticOpenSsl(join(root, "build", "openssl", "windows")) ?? bundledWindowsOpenSsl(root, clang);
    if (!installation) {
      throw new Error("PAPER_OPENSSL_ROOT must point to a target OpenSSL installation with static archives");
    }
    const { headers, libraries } = installation;
    const system = windows ? ["-lcrypt32", "-lbcrypt", "-ladvapi32", "-luser32", "-lws2_32"] : ["-pthread", "-ldl"];
    return ["-I", headers, ...libraries, ...system];
  }
  const metadata = spawnSync("pkg-config", ["--static", "--cflags", "--libs", "openssl"], { encoding: "utf8" });
  if (metadata.status !== 0) throw new Error("install the OpenSSL development package and pkg-config or set PAPER_OPENSSL_ROOT");
  return metadata.stdout.trim().split(/\s+/).map(argument =>
    argument === "-lssl" || argument === "-lcrypto" ? "-l:lib" + argument.slice(2) + ".a" : argument);
}

function runtimeArguments(source, target) {
  const fd = openSync(source, "r");
  let features;
  try {
    const header = Buffer.alloc(512);
    features = new Set(header.subarray(0, readSync(fd, header)).toString().split("\n"));
  } finally {
    closeSync(fd);
  }
  const args = ["-lm"];
  for (const [define, file] of [
    ["P_MEMORY_DOMAINS", "memory.c"],
    ["P_ASYNC", "async.c"],
    ["P_SYNCHRONIZATION", "synchronization.c"],
    ["P_JSON", "json.c"],
    ["P_FS", "fs.c"],
    ["P_PATH", "path.c"],
    ["P_PROCESS", "process.c"],
    ["P_CHILD_PROCESS", "child_process.c"],
    ["P_NET", "net.c"],
    ["P_HTTP", "http.c"],
    ["P_IO", "io.c"],
  ]) {
    if (!features.has("#define " + define + " 1")) continue;
    args.push(join(root, "runtime", file));
  }
  const uses = feature => features.has("#define " + feature + " 1");
  if (target === windowsTarget && uses("P_PROCESS")) args.push("-municode");
  if (target === linuxTarget && uses("P_CHILD_PROCESS") && !uses("P_PROCESS")) {
    args.push(join(root, "runtime", "process.c"));
  }
  if (target === linuxTarget && ["P_SYNCHRONIZATION", "P_PROCESS", "P_CHILD_PROCESS", "P_IO"].some(uses)) {
    args.push("-pthread");
  }
  if (uses("P_NET")) args.push(...(target === windowsTarget ? ["-lws2_32", "-ldnsapi"] : ["-lresolv"]));
  if (uses("P_HTTP")) args.push(join(root, "runtime", "tls.c"), ...openSslArguments(target));
  if (target === linuxTarget) args.push("-ldl");
  return args;
}

function artifactDestination(path) {
  const resolved = existsSync(path) ? realpathSync(path) : path;
  if (extname(resolved).toLowerCase() === ".paper") {
    throw new Error("refusing to overwrite a Paper source file");
  }
  return resolved;
}

function publishArtifact(artifact, destination) {
  const directory = dirname(destination);
  mkdirSync(directory, { recursive: true });
  const staging = mkdtempSync(join(directory, ".paper-build."));
  const temporary = join(staging, basename(destination));
  try {
    copyFileSync(artifact, temporary);
    renameSync(temporary, destination);
  } finally {
    rmSync(staging, { recursive: true, force: true });
  }
}

function paper(args) {
  if (!args.length || args[0] === "--help" || args[0] === "-h") {
    console.log(usage);
    return 0;
  }
  const opts = options(args);
  const build = buildDirectory(root, compilerTarget);
  const compiler = join(build, "stage2" + executableSuffix(compilerTarget));
  if (!existsSync(compiler)) throw new Error("run node bootstrap.mjs before using the Paper compiler");
  const compile = extras => compilerRun(compiler, compilerTarget, opts.source, { cwd: build, ...extras });
  if (opts.stage === "hir" || opts.stage === "mir") return compile({ stage: opts.stage });

  const work = mkdtempSync(join(build, ".paper."));
  const source = join(work, "program.c");
  try {
    const status = compile({ output: source });
    if (status !== 0) return status;
    const cc = ["--target=" + opts.target, "-std=gnu11", "-Werror=literal-range", opts.opt, "-I", join(root, "runtime"), source];
    const nativeSuffix = executableSuffix(opts.target);
    if (opts.command === "check") return run(clang, [...cc, "-fsyntax-only"]);
    if (opts.command === "run") {
      const binary = join(work, "program" + nativeSuffix);
      run(clang, [...cc, ...runtimeArguments(source, opts.target), "-o", binary]);
      return execute(binary, opts.target, { acceptFailure: true, args: opts.args });
    }
    if (opts.command === "emit-ir") {
      if (opts.stage === "llvm") return run(clang, [...cc, "-S", "-emit-llvm", "-o", "-"]);
      // Keep binary stdout semantics on Windows and avoid transcoding the C.
      const file = openSync(source, "r");
      try {
        const buffer = Buffer.alloc(65536);
        for (let count = readSync(file, buffer); count; count = readSync(file, buffer)) {
          process.stdout.write(Buffer.from(buffer.subarray(0, count)));
        }
      } finally {
        closeSync(file);
      }
      return 0;
    }

    const suffix = { native: nativeSuffix, c: ".c", "llvm-ir": ".ll", "llvm-bc": ".bc" }[opts.format];
    const destination = artifactDestination(opts.output ?? resolve(basename(opts.source, ".paper") + suffix));
    const artifact = opts.format === "c" ? source : join(work, "artifact" + suffix);
    if (opts.format === "native") run(clang, [...cc, ...runtimeArguments(source, opts.target), "-o", artifact]);
    else if (opts.format !== "c") {
      run(clang, [...cc, opts.format === "llvm-ir" ? "-S" : "-c", "-emit-llvm", "-o", artifact]);
    }
    publishArtifact(artifact, destination);
    console.log(destination);
    return 0;
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
}

try {
  process.exitCode = paper(process.argv.slice(2));
} catch (error) {
  console.error("paper: " + error.message);
  process.exitCode = 1;
}
