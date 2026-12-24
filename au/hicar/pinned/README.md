# Pinned binaries

`hicar-view` (md5 `3e388f6dc9cb41adcca7be2c84d160ad`, 32344 bytes) is the viewer / player the car runs
since HiCar 14 (also in `dist/cphud-carlife-probe-0.2`). `au/hicar/hicar-view.c` was changed on
2026-12-08 17:24 in a rewound session (focusType transient, an `InfoMix` stream; never tested), so
`product/tools/build_bundle.sh` packs this file whenever there is no viewer build in `au/hicar/out/`
(no AASIM_ROOT). The old `package_hicar_resident.sh` (archived 2026-12-24) packed it always.
