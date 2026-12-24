# Writes the Metal source (HEADER, then KERNELS) into OUTPUT as a C++ string.
file(READ "${HEADER}" header)
file(READ "${KERNELS}" kernels)
file(WRITE "${OUTPUT}" "#pragma once\n\nstatic constexpr const char* RISK_KERNELS_SOURCE = R\"RISKERON(#include <metal_stdlib>\n${header})RISKERON\"\nR\"RISKERON(\n${kernels})RISKERON\";\n")
