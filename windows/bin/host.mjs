import { spawnSync } from "node:child_process";
import { openSync, closeSync } from "node:fs";
import { join } from "node:path";

export const linuxTarget = "x86_64-unknown-linux-gnu";
export const windowsTarget = "x86_64-w64-windows-gnu";
export const nativeTarget = process.platform === "win32" ? windowsTarget : linuxTarget;

export function assertTarget(target) {
  if (target !== linuxTarget && target !== windowsTarget) {
    throw new Error("supported targets are " + linuxTarget + " and " + windowsTarget);
  }
  return target;
}

export function executableSuffix(target) {
  return target === windowsTarget ? ".exe" : "";
}

export function buildDirectory(root, target) {
  return target === windowsTarget ? join(root, "build", "windows") : join(root, "build");
}

export function winRunner(target) {
  if (target === windowsTarget && nativeTarget !== windowsTarget) {
    const runner = process.env.PAPER_WINDOWS_RUNNER;
    if (!runner) throw new Error("Windows executables require a Windows host or PAPER_WINDOWS_RUNNER");
    return runner;
  }
}

export function programPath(path, target) {
  // Wine maps the host's POSIX filesystem to drive Z: by default.
  return target === windowsTarget && nativeTarget !== windowsTarget ? "Z:" + path : path;
}

export function run(command, args, { cwd, env, output, acceptFailure = false } = {}) {
  const descriptor = output ? openSync(output, "w") : undefined;
  try {
    const result = spawnSync(command, args, {
      cwd, env, stdio: ["inherit", descriptor ?? "inherit", "inherit"],
    });
    if (result.error) throw new Error(command + ": " + result.error.message);
    if (result.signal) throw new Error(command + " terminated with " + result.signal);
    if (result.status !== 0 && !acceptFailure) throw new Error(command + " exited with status " + result.status);
    return result.status ?? 1;
  } finally {
    if (descriptor !== undefined) closeSync(descriptor);
  }
}

export function execute(path, target, options) {
  const runner = winRunner(target);
  const args = options?.args ?? [];
  return runner ? run(runner, [path, ...args], options) : run(path, args, options);
}

export function compilerRun(path, target, source, options = {}) {
  return execute(path, target, {
    cwd: options.cwd,
    output: options.output,
    acceptFailure: true,
    env: { ...process.env, PAPER_BOOT_SOURCE: programPath(source, target), PAPER_BOOT_IR: options.stage ?? "" },
  });
}
