# Paper for Paperclip

This repository contains the Paperclip package for Paper v0.7.0 on Linux and Windows x64. The compiler source is maintained in [Paperclip-lang/paper-compiler](https://github.com/Paperclip-lang/paper-compiler).

```sh
paperclip install -g paper
paper run hello.paper
```

Add the global commands directory printed by Paperclip to PATH. The installed `paper` is a native executable and runs without Node.js. The package installs Clang, LLD, the native C build files and OpenSSL through the [toolchain dependency](https://github.com/Paperclip-lang/toolchain). The first build unpacks the native toolchain into the user cache with the system `tar`. The Windows runner uses built-in Windows PowerShell to launch child processes with inherited standard streams. Set `PAPER_CLANG` explicitly to use your own compiler, including for cross-compilation.

## Package contents

The `linux/` and `windows/` directories contain the native compiler and runtime files from [Paper v0.7.0](https://github.com/Paperclip-lang/paper-compiler/releases/tag/v0.7.0). The `bin/` directory contains the same native runners as the release archives. The sources in `runner/` are written in Paper. The runners invoke the compiler and Clang directly for `check`, `run`, `build`, and `emit-ir`.

The compiler repository also builds this runner for its standalone archives. In a standalone installation, the runner uses Clang from PATH or from `PAPER_CLANG`.

To rebuild the runner with a working Paper compiler, use `paper build runner/main.paper -O2 -o bin/paper` on Linux or `paper build runner/main.paper -O2 -o bin/paper.exe` on Windows.

The runner sources also support Linux ARM64, Apple Silicon and Intel macOS. Standalone archives use the system Clang or `PAPER_CLANG`. A registry package staged from all five compiler archives selects the host toolchain automatically. On macOS, install Xcode Command Line Tools to supply Apple Clang and the SDK.

The compiler workflow stages the registry package with `node scripts/stage-package.mjs <unpacked archives> <new directory> <version>`. Use a Paperclip build that supports the `darwin` bin platform and publish the matching toolchain packages before publishing Paper.

When built with a compiler that supports static FFI bindings, the runner accepts `--static-ffi <library> <archive>` on native `build` and `run` commands. It links the selected FFI library and leaves other bindings dynamic. Additional archives and system libraries can be passed with `--link-archive` and `--link-lib`.

The root `paperclip.json` is the package manifest. To publish from a registry checkout, run `npm run publish:local -- /path/to/paperclip-paper` with that registry's `PAPERCLIP_DATA_DIR`. Use a new version for each publication.

## License

This package is licensed under the [Apache License 2.0](LICENSE). The bundled OpenSSL distribution retains its [original license](windows/build/openssl/windows/LICENSE.txt).
