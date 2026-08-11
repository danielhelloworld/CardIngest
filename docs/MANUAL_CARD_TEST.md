# Physical-card acceptance checklist

- Insert and remove an idle SD card; confirm arrival, pending-removal, and removal update the UI.
- Test direct SD, USB reader, GoPro, DJI, Insta360, and one generic DCIM card.
- Confirm label, file system, capacity, bus, model, classification, and confidence evidence.
- Import mixed JPEG/RAW/video/audio/sidecars in strict mode and inspect date directories.
- Repeat unchanged import; confirm zero copied files.
- Add one file and repeat; confirm only the new asset group is copied.
- Create same-name/different-content and different-name/same-content cases; verify no overwrite.
- Remove the card during scan, copy, and destination verification; restart and inspect recovery.
- Terminate the process after a full partial and after atomic rename; restart and reconcile.
- Fill a test destination until a write fails; confirm no formal unverified file appears.
- Tamper with a copied test destination before verification; confirm strict mode fails.
- Insert two cards in separate readers; confirm jobs do not share source identity or state.
- Validate the GUI at 100%, 125%, 150%, and 200% scaling and with long Chinese paths.
- Hash selected source/destination pairs with an independent BLAKE3 tool for comparison.

Use expendable test media. CardIngest has no source delete/format feature, but fault testing should
never use the only copy of valuable footage.
