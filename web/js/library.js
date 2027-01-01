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
  open386_web_run() {
    // Run the machine until a slice says it has stopped, 
    // with slices (open386_web_slice) that run the guest and
    // frames (open386_web_frame) that draw the monitor taking turns on the worker's event loop. 
    let loop = Module['loop'];
    if (!loop) {
      loop = Module['loop'] = { running: false, sliceAsked: false, frameAsked: false, lastFrame: 0, channel: new MessageChannel() };
      loop.askSlice = () => {
        if (loop.sliceAsked) return;
        loop.sliceAsked = true;
        loop.channel.port2.postMessage(0);
      };
      // A guest that keeps up gets one slice per frame, 
      // and one that is behind gets the next at once through a message to the worker itself, 
      // which has no timer delay and still lets the page's messages in between.
      loop.channel.port1.onmessage = () => {
        loop.sliceAsked = false;
        if (!loop.running) return;
        const more = Module['_open386_web_slice']();
        if (more < 0) loop.running = false;
        // No frames are asked for while nobody sees the page, and then the guest waits as well
        else if (more > 0 && performance.now() - loop.lastFrame < 250) loop.askSlice();
      };
      loop.frame = () => {
        loop.frameAsked = false;
        if (!loop.running) return;
        loop.lastFrame = performance.now();
        Module['_open386_web_frame']();
        loop.askSlice();
        loop.frameAsked = true;
        requestAnimationFrame(loop.frame);
      };
    }
    if (loop.running) return;
    loop.running = true;
    if (!loop.frameAsked) {
      loop.frameAsked = true;
      requestAnimationFrame(loop.frame);
    }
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
