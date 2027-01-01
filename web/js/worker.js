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
let floppyPath = null;                // the image in drive A, as its path in the emulator's in-memory file system
let diskPath = null;                  // the hard disk image, likewise
let imageSerial = 0;                  // every stored image gets a path of its own

// A hard disk image is not loaded into memory, it can be larger than what a tab is given. The emulator
// reads and writes a file in its file system as usual, and that file's bytes come from the visitor's own
// file, a chunk at a time and only when the guest reaches them. What the guest writes never touches the
// visitor's file: a chunk that was written to is kept in memory from then on and read from there.
const DISK_CHUNK = 64 * 1024;         // bytes read from the visitor's file at a time
const DISK_CACHE_CHUNKS = 512;        // unchanged chunks kept in memory (32 MiB), the longest unused goes first
const DISK_EIO = 29;                  // errno the emulator gets when the visitor's file cannot be read
const disks = new Map();              // by path: { file, size, clean, changed } of each hard disk image
const blobReader = new FileReaderSync();

// The chunk with that number, out of memory or out of the visitor's file. `writing` keeps it for good.
function diskChunk(disk, index, writing) {
  let chunk = disk.changed.get(index);
  if (chunk) return chunk;
  chunk = disk.clean.get(index);
  if (chunk) {
    disk.clean.delete(index);         // put back below, as the latest one used
  } else {
    const start = index * DISK_CHUNK;
    try {
      chunk = new Uint8Array(blobReader.readAsArrayBuffer(disk.file.slice(start, Math.min(start + DISK_CHUNK, disk.size))));
    } catch (error) {
      // The browser refuses a file that was changed, moved or deleted after it was chosen
      postMessage({ type: 'log', line: 'hard disk image "' + disk.file.name + '" can no longer be read: ' + error });
      throw new Module.FS.ErrnoError(DISK_EIO);
    }
  }
  if (writing) {
    disk.changed.set(index, chunk);
    return chunk;
  }
  disk.clean.set(index, chunk);
  if (disk.clean.size > DISK_CACHE_CHUNKS) disk.clean.delete(disk.clean.keys().next().value);
  return chunk;
}
// Copy `length` bytes between the emulator's memory at `offset` and the image at `position`. Returns how
// many were copied, fewer at the end of the image: it never grows.
function diskCopy(disk, heap, offset, length, position, writing) {
  const count = Math.max(0, Math.min(length, disk.size - position));
  let done = 0;
  while (done < count) {
    const index = Math.floor((position + done) / DISK_CHUNK);
    const inside = position + done - index * DISK_CHUNK;
    const chunk = diskChunk(disk, index, writing);
    const part = Math.min(count - done, chunk.length - inside);
    if (writing) chunk.set(heap.subarray(offset + done, offset + done + part), inside);
    else heap.set(chunk.subarray(inside, inside + part), offset + done);
    done += part;
  }
  return count;
}
// Make `path` a file of the emulator's file system that is backed by the visitor's file
function storeDisk(path, file) {
  const disk = { file, size: file.size, clean: new Map(), changed: new Map() };
  Module.FS.writeFile(path, new Uint8Array(0));
  // An in-memory file with no bytes of its own: it reports the image's size, and reads and writes go to diskCopy
  const node = Module.FS.lookupPath(path).node;
  node.usedBytes = disk.size;
  node.stream_ops = Object.assign({}, node.stream_ops, {
    read: (stream, heap, offset, length, position) => diskCopy(disk, heap, offset, length, position, false),
    write: (stream, heap, offset, length, position) => diskCopy(disk, heap, offset, length, position, true),
  });
  disks.set(path, disk);
}
// The image as it is now, without loading it: the visitor's file, with the chunks the guest changed in place
function diskBlob(disk) {
  const parts = [];
  let from = 0;                       // start of the unchanged bytes not added yet
  for (const index of Array.from(disk.changed.keys()).sort((a, b) => a - b)) {
    const chunk = disk.changed.get(index);
    if (index * DISK_CHUNK > from) parts.push(disk.file.slice(from, index * DISK_CHUNK));
    parts.push(chunk);
    from = index * DISK_CHUNK + chunk.length;
  }
  if (from < disk.size) parts.push(disk.file.slice(from, disk.size));
  return new Blob(parts, { type: 'application/octet-stream' });
}

// The emulator's loader (open386.js) reads this object when it starts
var Module = {
  canvas: null,
  print: line => postMessage({ type: 'log', line }),
  printErr: line => postMessage({ type: 'log', line }),
  onRuntimeInitialized() {
    postMessage({ type: 'ready' });
  },
  // The next two are called from src/main.c, through web/js/library.js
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
// to hand them over without a copy. `ok` is false when the emulator refused.
const requests = {
  // Keep an image where the emulator opens images from, its in-memory file system. Nothing uses it yet:
  // the reply has the path that start, insert and disk take. `kind` only names the file.
  // A floppy image comes as its `bytes`, a hard disk image as the visitor's `file`, which is not read here.
  store({ bytes, file, kind }) {
    const path = '/' + kind + (++imageSerial) + '.img';
    if (file) storeDisk(path, file);
    else Module.FS.writeFile(path, new Uint8Array(bytes), { canOwn: true });  // the file takes over the buffer
    return { path };
  },
  // Forget a stored image that is in no drive, with everything the guest wrote to it
  discard({ path }) {
    Module.FS.unlink(path);
    disks.delete(path);
    return {};
  },
  // Build the machine and boot it. `floppy` is the image for drive A and `disk` the hard disk, either can be null.
  start({ floppy, disk, floppyFirst, mhz }) {
    const args = ['-display', 'web', '-idle-skip', '-mhz', String(mhz), '-boot', floppyFirst ? 'a' : 'c'];
    if (floppy) args.push('-fda', floppy);
    if (disk) args.push('-hda', disk);
    // main either reports a running machine through onMachineStarted, or gives up and says why in the log
    Module.callMain(args);
    if (!started) return { ok: false };
    floppyPath = floppy;
    diskPath = disk;
    return { ok: true };
  },
  // Change the disk in drive A, null leaves the drive empty. The machine keeps running.
  insert({ path }) {
    if (!started) return { ok: false };
    if (!path) {
      Module.ccall('open386_web_eject', null, [], []);
    } else if (Module.ccall('open386_web_mount', 'number', ['string'], [path]) !== 0) {
      // Refused: the drive is empty now, so put the disk that was in it back
      if (floppyPath) Module.ccall('open386_web_mount', 'number', ['string'], [floppyPath]);
      return { ok: false };
    }
    floppyPath = path;
    return { ok: true };
  },
  // Attach a hard disk image, null takes the hard disk away. The machine restarts to find out.
  disk({ path }) {
    if (!started) return { ok: false };
    if (Module.ccall('open386_web_hard_disk', 'number', ['string', 'number'], [path || '', 1]) !== 0) {
      // Refused: no hard disk is attached now, so put the one before back, without restarting
      if (diskPath) Module.ccall('open386_web_hard_disk', 'number', ['string', 'number'], [diskPath, 0]);
      return { ok: false };
    }
    diskPath = path;
    return { ok: true };
  },
  // Choose the drive the machine boots from first, it restarts to boot in that order
  boot({ floppyFirst }) {
    return { ok: started && Module.ccall('open386_web_set_boot', 'number', ['number'], [floppyFirst ? 1 : 0]) === 0 };
  },
  // Change the clock speed of a machine that is running, it restarts from its boot drive
  speed({ mhz }) {
    return { ok: started && Module.ccall('open386_web_set_mhz', 'number', ['number'], [mhz]) === 0 };
  },
  // Restart the machine from its boot drive, also when it had stopped
  restart() {
    return { ok: started && Module.ccall('open386_web_restart', 'number', [], []) === 0 };
  },
  // The current state of a stored image, with everything the guest has written to it so far
  download({ path }) {
    const disk = disks.get(path);
    return { blob: disk ? diskBlob(disk) : new Blob([Module.FS.readFile(path)], { type: 'application/octet-stream' }) };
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

importScripts('open386.js');          // next to this file, and it looks for open386.wasm there as well
