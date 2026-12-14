// The public half of Isle Companion's offline update key (security audit 2026-12-12). The private half is kept offline,
// never in this repository or on the website, and signs download/version.json at every release. An update is installed
// only if version.json carries a valid signature by this key. The release tooling compares its key with the "hex:"
// line below; a test compares that line with the array.
// hex: c9259f333fc4c35b93d46345d95564d0df65e7ac3e6f6d2ce317f7185ced209c
// SHA-256 fingerprint: 26fbddad822e4c812fb6b065fe6c0bfe4211d02c84ab20e11bbc0264cbc433fc
#pragma once

namespace isle {

constexpr unsigned char kUpdatePublicKey[32] = {0xc9, 0x25, 0x9f, 0x33, 0x3f, 0xc4, 0xc3, 0x5b, 0x93, 0xd4, 0x63,
                                                0x45, 0xd9, 0x55, 0x64, 0xd0, 0xdf, 0x65, 0xe7, 0xac, 0x3e, 0x6f,
                                                0x6d, 0x2c, 0xe3, 0x17, 0xf7, 0x18, 0x5c, 0xed, 0x20, 0x9c};

}  // namespace isle
