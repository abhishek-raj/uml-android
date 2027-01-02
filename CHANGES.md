# Changes

## 0.24

**Stability.** These fix bugs in every earlier version:

- Programs could still read and change memory that had been freed and given to
  another program.
- The guest could freeze when Android ended one of its helper processes.
- An app with several threads could crash the whole guest.
- Locks shared between processor cores could lose updates, which could leave a
  program waiting forever.

**Memory.** RAM that the guest no longer uses goes back to the phone while it runs.
The app shows how much is in use.

**Alpine Linux**

- Physical keyboard, mouse and wheel, and copying text to and from the phone.
- Screen sizes up to 1920x1080.
- Optional compressed swap.
- Optional shared GPU buffers, which avoid copying each picture. With them, you can
  watch and control the desktop in a browser on the phone, or through SSH.

**App.** A clearer start screen, which stays on while you look at it.

If Android stops your guest, turn on **Disable child process restrictions** in
Developer options.
