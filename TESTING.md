# CardIngest testing

The complete automated, simulation, manual-device, and performance testing guide is in
[`docs/TESTING.md`](docs/TESTING.md). Run the default suite with:

```powershell
ctest --preset debug
```

The tests use temporary simulated cards and never require or modify a physical SD card.
