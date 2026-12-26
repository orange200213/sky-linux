# audio-topology (vendored reference)

Snapshot of https://github.com/linux-msm/audioreach-topology at commit
`592149f12d1606ba905f4a70dfa4d436c3aac160` (2026-11-27), without `.git/` and
`build/`.

This is the upstream AudioReach topology source set (m4 templates compiled with
`alsatplg` into ALSA SoC topology `-tplg.bin` files).  It is vendored here so
M11 (audio) work can build topologies offline in the WSL build environment:

    cd audio-topology
    cmake -B build
    cmake --build build          # needs m4 + alsatplg (alsa-utils)

The board topology for the Redmi 12 5G (SM4450 + WCD9370 + LPASS rx/tx/va
macros) is `sm4450/sm4450-sky.m4` (to be added in M11-03), modelled after
`qcm6490/QCM6490-IDP.m4`.

See `docs/audio-handoff/HANDOFF.md` and `docs/audio-handoff/NEXT-PROMPT-codex.md`.
