---
name: Physical PS1 Hardware Test Report
about: Report boot, CD-ROM, audio, voice, or Memory Card results on a real PlayStation 1 console
title: "[Hardware Test] SCPH-XXXX (Region) - Boot method"
labels: hardware-test
---

## Console & Setup
- **PSXGPT Release Version:** e.g. `v4.1` (or custom build commit)
- **Console Model:** e.g. `SCPH-5502` / `SCPH-7501` / `SCPH-101`
- **Region:** `NTSC-U` / `NTSC-J` / `PAL`
- **Boot Method:** `FreePSXBoot / Unirom` / `Tonyhax International` / `xStation` / `PSIO` / `Modchip + boot disc`
- **Media:** CD-R brand & burn speed (e.g. Verbatim 8x) or SD card model
- **Display:** CRT / OSSC / RetroTINK / TV

## Test Checklist (see `docs/TESTING.md`)
- [ ] Cold boot to Start Screen & 5-page About screen (`SELECT`)
- [ ] Casual chat (`hello!`, `my name is X`, `what is my name?`)
- [ ] Offline Wikipedia lookup (`who is albert einstein`)
- [ ] Specialist brain swap (`solve 3x + 7 = 22`, `why is ocean water salty?`)
- [ ] Art (`draw a dragon at sunset`, `neural draw a robot`, `dream`)
- [ ] Music (`compose spooky music`, `play boss battle music`)
- [ ] AI Voice (`SELECT -> Settings -> AI Voice`, `O:Stop`, long-reply breath pause)
- [ ] Memory Card save (~7s flash write) + cold-reboot reload (Slot 1 / Slot 2)
- [ ] Long session (10+ minutes)

## Observations / Issues / Photos
Describe anything notable (load times, CD drive behavior, PAL letterboxing, audio quality, crashes, or attach a photo of it running on your CRT!).
