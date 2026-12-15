#pragma once

// Only the release verification key belongs in a device or source archive.
namespace rlcd_update {
inline constexpr char release_key[] = R"KEY(-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAETdARqCIM+I+RmExptj+KCHQYReK8
OU8nWoQ2ZjKMoNoo9YMoQE/9uezoLnhmIiZ0N+luIJ5xSXXWilS5X77rmA==
-----END PUBLIC KEY-----
)KEY";
}
