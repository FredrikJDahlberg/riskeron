#!/usr/bin/env bash
# Writes the C++ codecs of src/main/sbe/sbe-risk.xml into src/main/generated/sbe. They are committed, so building needs
# neither Java nor the SBE tool. Use the SBE version that seqeron's versions.properties names (1.42.1).
#
#   tools/generate_codecs.sh sbe-all-1.42.1.jar            # from Maven Central, uk.co.real-logic:sbe-all
#   tools/generate_codecs.sh sbe-all-1.42.1.jar --check    # fail if the committed codecs are not current

set -euo pipefail

JAR="${1:?usage: $0 <sbe-all jar> [--check]}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMMITTED="${ROOT}/src/main/generated/sbe"

FRESH="$(mktemp -d)"
trap 'rm -rf "${FRESH}"' EXIT
java --add-opens java.base/jdk.internal.misc=ALL-UNNAMED \
    -Dsbe.output.dir="${FRESH}" -Dsbe.target.language=Cpp -Dsbe.cpp.namespaces.collapse=false \
    -Dsbe.validation.stop.on.error=true -Dsbe.validation.warnings.fatal=true \
    -jar "${JAR}" "${ROOT}/src/main/sbe/sbe-risk.xml"

if [[ "${2:-}" == "--check" ]]; then
    diff -r "${COMMITTED}" "${FRESH}" && echo "codecs are current"
else
    rm -rf "${COMMITTED}"
    mkdir -p "$(dirname "${COMMITTED}")"
    cp -R "${FRESH}" "${COMMITTED}"
fi
