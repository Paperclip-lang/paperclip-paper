# Paper for Paperclip

This repository contains the Paperclip package for Paper v0.2.0 on Linux and Windows x64. The compiler source is maintained in [Paperclip-lang/paper-compiler](https://github.com/Paperclip-lang/paper-compiler).

```sh
paperclip install -g paper
paper run hello.paper
```

Add the global commands directory printed by Paperclip to PATH. Paper needs Node.js 20+ and a native Clang toolchain (Clang 17+ on Linux or LLVM-MinGW on Windows). Set PAPER_CLANG to a compiler driver outside PATH. On Linux, programs that import std:http also need the OpenSSL static development libraries and pkg-config.

## Package contents

The `linux/` and `windows/` directories contain the original [Paper v0.2.0 release](https://github.com/nedobylskiy/paper-compiler/releases/tag/v0.2.0) files. The added Linux launcher resolves the global command symlink before invoking the packaged driver. Windows uses the packaged `paper.cmd`.

The root `paperclip.json` is the package manifest. To publish from a registry checkout, run `npm run publish:local -- /path/to/paperclip-paper` with that registry's `PAPERCLIP_DATA_DIR`. The [public `paper@0.2.0` release](https://clip.paperlang.org/package/paper?version=0.2.0) is immutable. Use a new version for a new publication.

## License

This package is licensed under the [Apache License 2.0](LICENSE). The bundled OpenSSL distribution retains its [original license](windows/build/openssl/windows/LICENSE.txt).
