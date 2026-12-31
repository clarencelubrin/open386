// SPDX-License-Identifier: GPL-2.0-or-later
// The emulator's own thread. The page (app.js) starts this worker, hands it the monitor's canvas and talks to
// it in messages. Here the emulator runs as fast as it can without ever holding up the page.
//
// From the page:  { type: 'canvas', canvas }           the monitor, sent once before anything else
//                 { type: 'key', key, pressed }        a key, as its scan code set 1 make code
//                 { type: 'char', code }               a character typed on an on-screen keyboard, as ASCII
//                 { type: 'mouse', dx, dy, buttons }   mouse motion and buttons, while the page holds the pointer
//                 { type, id, ... }                    a request, one of `requests` below
// To the page:    { type: 'ready' }                    the emulator is loaded and can take an image
//                 { type: 'log', line }                a line the emulator printed
//                 { type: 'stopped', code }            the machine stopped, code is one of enum machine_exit
//                 { type: 'crashed', reason }          the emulator itself failed
//                 { type: 'reply', id, ... }           the answer to the request with that id, `error` if it failed
'use strict';

let started = false;                  // set by the emulator once a machine is running
let imagePath = null;                 // where the mounted image is in the emulator's in-memory file system
let imageSerial = 0;                  // every mounted image gets a path of its own

// The emulator's loader (open386.js) reads this object when it starts
var Module = {
  canvas: null,
  print: line => postMessage({ type: 'log', line }),
  printErr: line => postMessage({ type: 'log', line }),
  onRuntimeInitialized() {
    postMessage({ type: 'ready' });
  },
  // The next two are called from src/main.c, through web/library.js
  onMachineStarted() {
    started = true;
  },
  onMachineStopped(code) {
    postMessage({ type: 'stopped', code });
  },
  onAbort(reason) {
    postMessage({ type: 'crashed', reason: String(reason || '') });
  },
};

// What the page can ask for. Each returns the fields of its reply, and may add buffers to `transfer`
// to hand them over without a copy.
const requests = {
  // Put a floppy image in drive A: the first one boots the machine, a later one replaces what is running,
  // the disk is swapped and the machine restarts from it. `ok` is false when the image was refused.
  mount({ bytes, mhz }) {
    const path = '/floppy' + (++imageSerial) + '.img';
    Module.FS.writeFile(path, new Uint8Array(bytes));
    if (!started) {
      // main either reports a running machine through onMachineStarted, or gives up and says why in the log
      Module.callMain(['-fda', path, '-display', 'web', '-idle-skip', '-mhz', String(mhz)]);
      if (!started) {
        Module.FS.unlink(path);
        return { ok: false };
      }
    } else if (Module.ccall('open386_web_mount', 'number', ['string', 'number'], [path, 1]) !== 0) {
      // Refused: the drive is empty now, so put the disk that was in it back, without restarting
      Module.FS.unlink(path);
      Module.ccall('open386_web_mount', 'number', ['string', 'number'], [imagePath, 0]);
      return { ok: false };
    }
    if (imagePath) Module.FS.unlink(imagePath);   // the previous disk is gone with its unsaved changes
    imagePath = path;
    return { ok: true };
  },
  // The current state of the disk, with everything the guest has written so far
  download(message, transfer) {
    const bytes = Module.FS.readFile(imagePath);
    transfer.push(bytes.buffer);
    return { bytes };
  },
  // Change the clock speed of a machine that is running, it restarts from the disk in the drive
  speed({ mhz }) {
    return { ok: started && Module.ccall('open386_web_set_mhz', 'number', ['number'], [mhz]) === 0 };
  },
};

onmessage = event => {
  const message = event.data;
  switch (message.type) {
    case 'canvas':
      Module.canvas = message.canvas;
      break;
    // Input is only queued here, the machine takes it at the start of its next frame
    case 'key':
      if (started) Module.ccall('open386_web_key', null, ['number', 'number'], [message.key, message.pressed ? 1 : 0]);
      break;
    case 'char':
      if (started) Module.ccall('open386_web_char', null, ['number'], [message.code]);
      break;
    case 'mouse':
      if (started) Module.ccall('open386_web_mouse', null, ['number', 'number', 'number'], [message.dx, message.dy, message.buttons]);
      break;
    default: {
      // A request that fails still answers, or the page would wait for ever
      const transfer = [];
      let reply;
      try {
        reply = requests[message.type](message, transfer);
      } catch (error) {
        reply = { error: String(error) };
      }
      postMessage(Object.assign({ type: 'reply', id: message.id }, reply), transfer);
    }
  }
};

importScripts('open386.js');
