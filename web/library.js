// SPDX-License-Identifier: GPL-2.0-or-later
// Calls from the emulator (src/main.c) into the page, linked into the web build with --js-library.
// The page reacts by defining onMachineStarted / onMachineStopped on its Module object.
addToLibrary({
  // The machine was built and is about to run its first frame.
  open386_web_started() {
    if (Module['onMachineStarted']) Module['onMachineStarted']();
  },
  // The machine stopped for good, exitCode is one of enum machine_exit.
  open386_web_stopped(exitCode) {
    if (Module['onMachineStopped']) Module['onMachineStopped'](exitCode);
  },
});
