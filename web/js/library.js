// SPDX-License-Identifier: GPL-2.0-or-later
// Calls from the emulator (src/main.c, src/ui/display_web.c) into its worker, linked into the web build
// with --js-library. The worker (web/js/worker.js) reacts by defining onMachineStarted / onMachineStopped
// on its Module object, and gives the monitor's canvas as Module.canvas.
addToLibrary({
  // A new frame for the monitor: width x height pixels of 4 bytes, R G B A, at `pixels` in the emulator's memory.
  open386_web_show_frame(pixels, width, height) {
    const canvas = Module['canvas'];
    if (!canvas) return;
    // The guest changed resolution: the canvas holds exactly the frame, the page's CSS stretches it to 4:3
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    if (!Module['screen']) Module['screen'] = canvas.getContext('2d', { alpha: false });
    // A fresh view every frame: the memory behind HEAPU8 is replaced when the heap grows
    const bytes = new Uint8ClampedArray(HEAPU8.buffer, pixels, width * height * 4);
    Module['screen'].putImageData(new ImageData(bytes, width, height), 0, 0);
  },
  // The machine was built and is about to run its first frame.
  open386_web_started() {
    if (Module['onMachineStarted']) Module['onMachineStarted']();
  },
  // The machine stopped for good, exitCode is one of enum machine_exit.
  open386_web_stopped(exitCode) {
    if (Module['onMachineStopped']) Module['onMachineStopped'](exitCode);
  },
});
