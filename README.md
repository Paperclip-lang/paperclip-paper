# Paper for Paperclip

This repository contains the Paperclip package for Paper v0.2.0 on Linux and Windows x64. The compiler source is maintained in [Paperclip-lang/paper-compiler](https://github.com/Paperclip-lang/paper-compiler).

```sh
paperclip install -g paper
paper run hello.paper
```

Add the global commands directory printed by Paperclip to PATH. Paper needs Node.js 20+. The package installs Clang, LLD, the native C build files and OpenSSL through the [toolchain dependency](https://github.com/Paperclip-lang/toolchain). The first run unpacks the native toolchain into the user cache. Set `PAPER_CLANG` explicitly to use your own compiler, including for cross-compilation.

## Package contents

The `linux/` and `windows/` directories contain the original [Paper v0.2.0 compiler release](https://github.com/nedobylskiy/paper-compiler/releases/tag/v0.2.0) files. Paperclip package version 0.2.1 adds the toolchain dependency. The launchers in `bin/` configure it before invoking the original compiler driver.

The root `paperclip.json` is the package manifest. To publish from a registry checkout, run `npm run publish:local -- /path/to/paperclip-paper` with that registry's `PAPERCLIP_DATA_DIR`. The [public `paper@0.2.0` release](https://clip.paperlang.org/package/paper?version=0.2.0) is immutable. Use a new version for a new publication.

## License

This package is licensed under the [Apache License 2.0](LICENSE). The bundled OpenSSL distribution retains its [original license](windows/build/openssl/windows/LICENSE.txt).
