# Samsung SSC for OnePlus 15

License: GNU GPL v3 or later, see LICENSE. No warranty. Full source is in source/.

- CodecInjector by wxxsfxyzm, GPL-3.0, commit a2d652fb3ed250c07eb32a8f50f5693cbced2f9d
  https://github.com/wxxsfxyzm/CodecInjector (codec object, negotiation and hook design; modified, December 2026)
- samsung-ssc-encoder by WillyBilly06 (William Ho), BSD-3-Clause, commit 94f1896f1b80830554b0cc8deec47ab04130e19f
  https://github.com/WillyBilly06/samsung-ssc-encoder (unmodified; parts from Opus 1.1; see source/encoder/LICENSE)
- XZ Embedded by Lasse Collin and Igor Pavlov, 0BSD
  https://github.com/tukaani-project/xz-embedded (unmodified; unpacks the library's list of function names)
- Zygisk API header by topjohnwu, 0BSD

Samsung, Galaxy, OnePlus and Android are trademarks of their owners. Not affiliated with or endorsed by them.

Build: run source/build.sh on Linux with clang, lld, llvm, git and a JDK (for jni.h).
