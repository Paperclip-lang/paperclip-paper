import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, renameSync, rmSync } from "node:fs";
import { availableParallelism } from "node:os";
import { delimiter, dirname, join, resolve, sep } from "node:path";

export function staticOpenSsl(prefix) {
  const headers = join(prefix, "include");
  if (!existsSync(join(headers, "openssl", "ssl.h"))) return;
  for (const name of ["lib", "lib64"]) {
    const directory = join(prefix, name);
    const libraries = [join(directory, "libssl.a"), join(directory, "libcrypto.a")];
    if (libraries.every(existsSync)) return { headers, libraries };
  }
}

function buildStep(command, args, cwd, env) {
  const result = spawnSync(command, args, { cwd, env, stdio: ["ignore", 2, 2] });
  if (result.error) {
    throw new Error("OpenSSL build requires " + command + ": " + result.error.message);
  }
  if (result.status !== 0) {
    throw new Error("OpenSSL " + command + " failed (" + (result.signal ?? result.status) + ")");
  }
}

export function bundledWindowsOpenSsl(root, clang) {
  const source = join(root, "third_party", "openssl");
  const configure = join(source, "Configure");
  if (!existsSync(configure)) {
    throw new Error("initialize OpenSSL with git submodule update --init third_party/openssl");
  }
  const git = spawnSync("git", ["-C", source, "rev-parse", "HEAD"], { encoding: "utf8" });
  if (git.status !== 0) throw new Error("could not read the OpenSSL submodule revision");
  const revision = git.stdout.trim();
  if (!/^[\da-f]{40}$/i.test(revision)) throw new Error("invalid OpenSSL submodule revision");

  const cache = join(root, "build", "openssl", "windows");
  const destination = join(cache, revision);
  const installed = staticOpenSsl(destination);
  if (installed) return installed;

  mkdirSync(cache, { recursive: true });
  const work = mkdtempSync(join(cache, ".build-"));
  const prefix = join(work, "install");
  const unix = path => path.split(sep).join("/");
  const toolDirectory = dirname(clang);
  const env = {
    ...process.env,
    CC: "clang",
    AR: "ar",
    RANLIB: "ranlib",
    PATH: toolDirectory === "." ? process.env.PATH : resolve(toolDirectory) + delimiter + process.env.PATH,
  };
  try {
    console.error("Building static OpenSSL for Windows (" + revision.slice(0, 12) + ")");
    buildStep("perl", [
      unix(configure), "mingw64", "--cross-compile-prefix=x86_64-w64-mingw32-",
      "no-shared", "no-module", "no-tests", "no-apps", "--prefix=" + unix(prefix),
    ], work, env);
    buildStep("make", ["-s", "-j", String(Math.min(availableParallelism(), 8))], work, env);
    buildStep("make", ["-s", "install_dev"], work, env);
    if (!staticOpenSsl(prefix)) throw new Error("OpenSSL build did not install its static archives");
    try {
      renameSync(prefix, destination);
    } catch (error) {
      // Another build may have published this revision while this one was running.
      if (!staticOpenSsl(destination)) throw error;
    }
    return staticOpenSsl(destination);
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
}
