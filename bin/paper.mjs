const platform = process.platform === "win32" ? "windows" : "linux";

try {
  if (!process.env.PAPER_CLANG) {
    const { prepareToolchain } = await import("../../toolchain/lib/toolchain.mjs");
    const tools = prepareToolchain();
    process.env.PAPER_CLANG = tools.clang;
    if (tools.openSslRoot && !process.env.PAPER_OPENSSL_ROOT &&
        !process.argv.includes("x86_64-w64-windows-gnu") && !process.env.PAPER_WINDOWS_RUNNER) {
      process.env.PAPER_OPENSSL_ROOT = tools.openSslRoot;
    }
  }
  await import(`../${platform}/bin/paper.mjs`);
} catch (error) {
  console.error("paper: " + error.message);
  process.exitCode = 1;
}
