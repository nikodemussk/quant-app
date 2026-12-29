#!/usr/bin/env bash
# Builds the warm path with the JDK alone (no Gradle, no downloads): out/quant-warm.jar.
# Needs JDK 21 or newer. On Windows use build.ps1.
set -euo pipefail
cd "$(dirname "$0")"
rm -rf out/classes out/test-classes && mkdir -p out/classes out/test-classes
javac --release 21 -Xlint:all -Werror -d out/classes $(find src/main/java -name '*.java')
jar --create --file out/quant-warm.jar --main-class com.quantapp.warm.app.Bootstrap -C out/classes .
javac --release 21 -cp out/classes -d out/test-classes $(find src/test/java -name '*.java')
echo "built out/quant-warm.jar"
