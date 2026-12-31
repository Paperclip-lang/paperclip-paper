import { chmodSync, copyFileSync, cpSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../", import.meta.url));
const [archives, output, version] = process.argv.slice(2);
if (!archives || !output || !version) {
  throw new Error("usage: node scripts/stage-package.mjs <unpacked archives> <new directory> <version>");
}

const destination = resolve(output);
const platforms = new Map([
  ["linux-x64", "linux"],
  ["windows-x64", "windows"],
  ["linux-arm64", "linux-arm64"],
  ["macos-arm64", "macos-arm64"],
  ["macos-x64", "macos-x64"],
]);
const manifest = JSON.parse(readFileSync(join(root, "paperclip.json"), "utf8"));
manifest.version = version;
manifest.description = "Native Paper compiler with toolchain support for Linux, Windows and macOS.";
manifest.bin.paper.darwin = "./bin/paper";
manifest.dependencies.toolchain = "23.1.9";
manifest.files = ["bin", ...platforms.values(), "README.md", "LICENSE"];

mkdirSync(destination);
mkdirSync(join(destination, "bin"));
for (const [platform, directory] of platforms) {
  const source = join(archives, "paper-" + platform);
  const windows = directory === "windows";
  const runner = windows ? "paper.exe" : "paper";
  const packaged = join(destination, directory);
  mkdirSync(packaged);
  for (const component of ["build", "runtime", "examples"]) {
    cpSync(join(source, component), join(packaged, component), { recursive: true });
  }
  const entry = join(destination, "bin", windows ? runner : "paper-" + directory);
  copyFileSync(join(source, "bin", runner), entry);
  if (!windows) chmodSync(entry, 0o755);
}
for (const file of ["README.md", "LICENSE"]) {
  copyFileSync(join(root, file), join(destination, file));
}
copyFileSync(join(root, "packaging", "paper-posix"), join(destination, "bin", "paper"));
chmodSync(join(destination, "bin", "paper"), 0o755);
writeFileSync(join(destination, "paperclip.json"), JSON.stringify(manifest, null, 2) + "\n");
