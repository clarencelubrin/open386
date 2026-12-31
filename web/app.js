// SPDX-License-Identifier: GPL-2.0-or-later
// The page side of the web build: mounting images, the navbar, the log panel, alerts, keyboard and mouse.
// The emulator itself runs in a worker (worker.js) on a thread of its own, this file talks to it in messages.
'use strict';
const LOG_MAX_LINES = 1000;           // emulator messages kept for the log panel
const ALERT_LOG_LINES = 6;            // how many of the latest ones an alert quotes
// The emulator's own default is 33 MHz, which asks for 33 million guest instructions every second.
// A browser runs a few million, and a guest that waits on its timer then runs in slow motion.
const DEFAULT_MHZ = 16;               // clock speed of a first visit
const MHZ_KEY = 'open386.mhz';        // where the browser keeps the visitor's choice

const canvas    = document.getElementById('canvas');
const dropzone  = document.getElementById('dropzone');
const dropTitle = document.getElementById('drop-title');
const picker    = document.getElementById('picker');
const download  = document.getElementById('download');
const speed     = document.getElementById('speed');
const speedMenu = document.getElementById('speed-menu');
const softKeys  = document.getElementById('soft-keys');
const softBar   = document.getElementById('soft-bar');
const logToggle = document.getElementById('log-toggle');
const logPanel  = document.getElementById('log-panel');
const logBox    = document.getElementById('log');
const alertBox  = document.getElementById('alert');

let ready = false;                    // the emulator is loaded and can take an image
let machineStarted = false;           // a machine is running in the worker, or was until it stopped
let crashed = false;                  // the emulator itself failed, only a reload helps
let imageName = null;                 // name of the mounted file, reused for the download
let waitingFile = null;               // a file given before the emulator finished loading
let mhz = DEFAULT_MHZ;                // clock speed of the machine, or of the next one
const logLines = [];
let logTotal = 0;                     // lines logged since the page loaded
let logMark = 0;                      // value of logTotal when the current action began

function log(line) {
  logLines.push(line);
  if (logLines.length > LOG_MAX_LINES) logLines.shift();
  logTotal++;
  if (!logPanel.hidden) renderLog();
}
function renderLog() {
  logBox.textContent = logLines.join('\n');
  logBox.scrollTop = logBox.scrollHeight;
}
// One modal for everything that goes wrong. `fatal` offers a reload, because nothing else can be done.
function showAlert(title, text, fatal) {
  document.getElementById('alert-title').textContent = title;
  document.getElementById('alert-text').textContent = text;
  // Quote what the emulator said during the action that failed
  const fresh = Math.min(logTotal - logMark, ALERT_LOG_LINES, logLines.length);
  const detail = document.getElementById('alert-detail');
  detail.textContent = fresh > 0 ? logLines.slice(-fresh).join('\n') : '';
  detail.hidden = fresh <= 0;
  document.getElementById('alert-reload').hidden = !fatal;
  if (document.pointerLockElement) document.exitPointerLock();    // give the pointer back to answer the alert
  if (!alertBox.open) alertBox.showModal();
}
// Why the machine stopped, from enum machine_exit in src/machine/machine.h
function stopReason(code) {
  switch (code) {
    case 0:  return 'The guest ended normally.';
    case 2:  return 'The guest crashed (triple fault).';
    case 3:  return 'The guest halted with interrupts disabled, nothing can wake it.';
    case 4:  return 'The guest halted with nothing left to wake it.';
    default: return 'The emulator stopped with exit code ' + code + '.';
  }
}
function setDropTitle(text, busy) {
  dropTitle.textContent = text;
  dropzone.classList.toggle('busy', busy);
}

// The emulator's worker. Its messages are listed at the top of worker.js.
const worker = new Worker('worker.js');
const pending = new Map();            // requests the worker has not answered yet, by id
let requestSerial = 0;

// Ask the worker for one of its requests and wait for the answer. Buffers in `transfer` are handed over, not copied.
function ask(type, fields, transfer) {
  return new Promise((resolve, reject) => {
    const id = ++requestSerial;
    pending.set(id, { resolve, reject });
    worker.postMessage(Object.assign({ type, id }, fields), transfer || []);
  });
}
function emulatorCrashed(reason) {
  crashed = true;
  for (const request of pending.values()) request.reject(new Error(reason));    // no answer will come
  pending.clear();
  showAlert('The emulator crashed', reason + ' Reload the page to start again.', true);
}
worker.onmessage = event => {
  const message = event.data;
  switch (message.type) {
    case 'ready':
      ready = true;
      setDropTitle('Drop a floppy image here, or click to choose one', false);
      if (waitingFile) mount(waitingFile);
      break;
    case 'log':
      log(message.line);
      break;
    case 'stopped':
      // The last frame stays on screen behind the alert, the disk can still be downloaded
      showAlert('Machine stopped', stopReason(message.code) + ' Mount a floppy image to start again.', false);
      break;
    case 'crashed':
      emulatorCrashed(message.reason || 'It stopped unexpectedly.');
      break;
    case 'reply': {
      const request = pending.get(message.id);
      if (!request) break;            // already given up on, the emulator crashed meanwhile
      pending.delete(message.id);
      if (message.error) request.reject(new Error(message.error));
      else request.resolve(message);
      break;
    }
  }
};
// The worker's script failed outside the emulator's own abort path, or could not be loaded at all
worker.onerror = event => {
  event.preventDefault();
  emulatorCrashed(event.message || 'The emulator could not be loaded.');
};

// The worker draws the monitor itself: the canvas is handed over once, and its pixels are the worker's from then on
if (canvas.transferControlToOffscreen) {
  const monitor = canvas.transferControlToOffscreen();
  worker.postMessage({ type: 'canvas', canvas: monitor }, [monitor]);
} else {
  crashed = true;
  showAlert('This browser cannot run the emulator', 'It draws its screen from a worker thread, which this browser does not support. A current Chrome, Edge, Firefox or Safari does.', false);
}

// Give the emulator a floppy image: the first one boots the machine, a later one replaces what is running:
// the disk in drive A is swapped and the machine restarts from it
async function mount(file) {
  if (crashed) {
    showAlert('The emulator crashed', 'It cannot take another disk. Reload the page to start again.', true);
    return;
  }
  if (!ready) {                       // still loading: start as soon as it can
    waitingFile = file;
    setDropTitle('Loading the emulator, "' + file.name + '" starts when it is ready…', true);
    return;
  }
  waitingFile = null;
  logMark = logTotal;
  const first = !machineStarted;
  if (first) setDropTitle('Starting "' + file.name + '"…', true);
  // The worker copies the image into the emulator's file system, which is where it opens images from
  const bytes = await file.arrayBuffer();
  const answer = await ask('mount', { bytes, mhz }, [bytes]);

  if (!answer.ok && !machineStarted) {
    setDropTitle('Drop a floppy image here, or click to choose one', false);
    showAlert('Could not start', '"' + file.name + '" was not accepted as a floppy image. Try another one.', false);
    return;
  }
  if (!answer.ok) {
    // The worker has put the disk that was in the drive back, without restarting
    showAlert('Could not mount', '"' + file.name + '" was not accepted as a floppy image. "' + imageName + '" is still in the drive.', false);
    return;
  }
  machineStarted = true;
  dropzone.hidden = true;             // from here on the stage is the guest's monitor
  imageName = file.name;
  download.disabled = false;
  document.title = file.name + ' - open386';
  if (alertBox.open) alertBox.close();    // a "machine stopped" alert is answered by the new disk
}

// Drop anywhere in the window, before or after the machine started
window.addEventListener('dragover', event => {
  event.preventDefault();
  document.body.classList.add('dragging');
});
window.addEventListener('dragleave', event => {
  if (!event.relatedTarget) document.body.classList.remove('dragging');   // left the window, not just a child
});
window.addEventListener('drop', event => {
  event.preventDefault();             // or the browser would open the file in place of this page
  document.body.classList.remove('dragging');
  const file = event.dataTransfer.files[0];
  if (file) mount(file);
});

// Clicking the empty stage, Enter / Space on it, or the mount button opens the file chooser instead
dropzone.addEventListener('click', () => picker.click());
dropzone.addEventListener('keydown', event => {
  if (event.key === 'Enter' || event.key === ' ') {
    event.preventDefault();
    picker.click();
  }
});
document.getElementById('mount').addEventListener('click', event => {
  event.currentTarget.blur();         // or Space and Enter typed for the guest would press it again
  picker.click();
});
picker.addEventListener('change', () => {
  const file = picker.files[0];
  picker.value = '';                  // so choosing the same file again still fires
  if (file) mount(file);
});

download.addEventListener('click', async () => {
  download.blur();
  // The current state of the disk, with everything the guest has written so far
  const { bytes } = await ask('download');
  const url = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
  const link = document.createElement('a');
  link.href = url;
  link.download = imageName || 'floppy.img';
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
});

// Clock speed: the -mhz of the machine. It is kept for the next visit, and a machine that is running
// restarts with it, because its timer and clock chips cannot change speed half way.
const speedChoices = Array.from(speedMenu.querySelectorAll('button'));
function showSpeed() {
  speed.textContent = mhz + ' MHz';
  for (const choice of speedChoices) choice.setAttribute('aria-pressed', String(Number(choice.dataset.mhz) === mhz));
}
function setSpeedMenuOpen(open) {
  speedMenu.hidden = !open;
  speed.setAttribute('aria-expanded', String(open));
  if (open) speedChoices.find(choice => Number(choice.dataset.mhz) === mhz).focus();
  else if (document.activeElement) document.activeElement.blur();   // or keys typed for the guest would press it again
}
async function setSpeed(value) {
  if (value === mhz) return;
  if (machineStarted && !crashed) {
    logMark = logTotal;
    const answer = await ask('speed', { mhz: value });
    if (!answer.ok) {
      showAlert('Could not change the speed', 'The emulator did not accept ' + value + ' MHz.', false);
      return;
    }
  }
  mhz = value;
  showSpeed();
  try {
    localStorage.setItem(MHZ_KEY, String(mhz));
  } catch (error) {
    // storage is switched off in this browser: the choice lasts until the page closes
  }
}
try {
  const stored = Number(localStorage.getItem(MHZ_KEY));
  if (speedChoices.some(choice => Number(choice.dataset.mhz) === stored)) mhz = stored;
} catch (error) {
  // no storage, the default stays
}
showSpeed();
speed.addEventListener('click', () => setSpeedMenuOpen(speedMenu.hidden));
for (const choice of speedChoices) {
  choice.addEventListener('click', () => {
    setSpeedMenuOpen(false);
    setSpeed(Number(choice.dataset.mhz));
  });
}
// A click anywhere else, or Esc, closes the menu without a choice
document.addEventListener('pointerdown', event => {
  if (!speedMenu.hidden && !event.target.closest('.menu-anchor')) setSpeedMenuOpen(false);
});
document.addEventListener('keydown', event => {
  if (event.key === 'Escape' && !speedMenu.hidden) setSpeedMenuOpen(false);
});

// Log panel. The monitor's box shrinks to make room, the frame is stretched into whatever size that is.
function setLogOpen(open) {
  logPanel.hidden = !open;
  document.body.classList.toggle('log-open', open);
  logToggle.setAttribute('aria-pressed', String(open));
  const tip = open ? 'Hide the emulator log' : 'Show the emulator log';
  logToggle.dataset.tip = tip;
  logToggle.setAttribute('aria-label', tip);
  if (open) renderLog();
}
logToggle.addEventListener('click', () => {
  logToggle.blur();
  setLogOpen(logPanel.hidden);
});
document.getElementById('log-close').addEventListener('click', () => setLogOpen(false));

// Keyboard. A key travels to the worker as its scan code set 1 make code, the number a PC keyboard sends
// for that position, whatever letter the visitor's layout prints on it. KEY_EXTENDED marks the keys the
// enhanced keyboard added, which send an E0h prefix first.
const KEY_EXTENDED = 0x100;
const KEYS = {
  Escape: 0x01,
  Digit1: 0x02, Digit2: 0x03, Digit3: 0x04, Digit4: 0x05, Digit5: 0x06,
  Digit6: 0x07, Digit7: 0x08, Digit8: 0x09, Digit9: 0x0A, Digit0: 0x0B,
  Minus: 0x0C, Equal: 0x0D, Backspace: 0x0E, Tab: 0x0F,
  KeyQ: 0x10, KeyW: 0x11, KeyE: 0x12, KeyR: 0x13, KeyT: 0x14,
  KeyY: 0x15, KeyU: 0x16, KeyI: 0x17, KeyO: 0x18, KeyP: 0x19,
  BracketLeft: 0x1A, BracketRight: 0x1B, Enter: 0x1C, ControlLeft: 0x1D,
  KeyA: 0x1E, KeyS: 0x1F, KeyD: 0x20, KeyF: 0x21, KeyG: 0x22,
  KeyH: 0x23, KeyJ: 0x24, KeyK: 0x25, KeyL: 0x26,
  Semicolon: 0x27, Quote: 0x28, Backquote: 0x29, ShiftLeft: 0x2A, Backslash: 0x2B,
  KeyZ: 0x2C, KeyX: 0x2D, KeyC: 0x2E, KeyV: 0x2F, KeyB: 0x30, KeyN: 0x31, KeyM: 0x32,
  Comma: 0x33, Period: 0x34, Slash: 0x35, ShiftRight: 0x36, NumpadMultiply: 0x37,
  AltLeft: 0x38, Space: 0x39, CapsLock: 0x3A,
  F1: 0x3B, F2: 0x3C, F3: 0x3D, F4: 0x3E, F5: 0x3F, F6: 0x40, F7: 0x41, F8: 0x42, F9: 0x43, F10: 0x44,
  NumLock: 0x45, ScrollLock: 0x46,
  Numpad7: 0x47, Numpad8: 0x48, Numpad9: 0x49, NumpadSubtract: 0x4A,
  Numpad4: 0x4B, Numpad5: 0x4C, Numpad6: 0x4D, NumpadAdd: 0x4E,
  Numpad1: 0x4F, Numpad2: 0x50, Numpad3: 0x51, Numpad0: 0x52, NumpadDecimal: 0x53,
  IntlBackslash: 0x56, F11: 0x57, F12: 0x58,
  NumpadEnter: KEY_EXTENDED | 0x1C, ControlRight: KEY_EXTENDED | 0x1D,
  NumpadDivide: KEY_EXTENDED | 0x35, AltRight: KEY_EXTENDED | 0x38,
  Home: KEY_EXTENDED | 0x47, ArrowUp: KEY_EXTENDED | 0x48, PageUp: KEY_EXTENDED | 0x49,
  ArrowLeft: KEY_EXTENDED | 0x4B, ArrowRight: KEY_EXTENDED | 0x4D, End: KEY_EXTENDED | 0x4F,
  ArrowDown: KEY_EXTENDED | 0x50, PageDown: KEY_EXTENDED | 0x51,
  Insert: KEY_EXTENDED | 0x52, Delete: KEY_EXTENDED | 0x53,
};
const heldKeys = new Set();           // codes of the keys that are down in the guest

function onKey(event) {
  const key = KEYS[event.code];
  if (!key || !machineStarted || crashed) return;
  // A character typed into the on-screen keyboard's field arrives through its text, further down
  if (event.target === softKeys && event.key.length === 1 && !event.ctrlKey && !event.altKey && !event.metaKey) return;
  const pressed = event.type === 'keydown';
  if (pressed) {
    // A press belongs to the page while an alert or the speed menu is open, or one of its buttons has focus
    if (alertBox.open || !speedMenu.hidden) return;
    if (event.target instanceof Element && event.target.closest('button, input, dialog')) return;
    // Ctrl+Alt+G gives the pointer to the guest or takes it back, and is not seen by the guest
    if (event.code === 'KeyG' && event.ctrlKey && event.altKey) {
      event.preventDefault();
      if (!event.repeat) setPointerCaptured(document.pointerLockElement !== canvas);
      return;
    }
    heldKeys.add(event.code);
  } else if (!heldKeys.delete(event.code)) {
    return;                           // a release whose press the guest never saw
  }
  // The key is the guest's: F5 must not reload the page, nor Tab leave the monitor.
  // F11, F12 and the Windows / Command key keep their meaning in the browser as well.
  if (!event.metaKey && event.code !== 'F11' && event.code !== 'F12') event.preventDefault();
  worker.postMessage({ type: 'key', key, pressed });
}
window.addEventListener('keydown', onKey);
window.addEventListener('keyup', onKey);
// The releases of keys held while the window loses focus never arrive here, so make them up
window.addEventListener('blur', () => {
  for (const code of heldKeys) worker.postMessage({ type: 'key', key: KEYS[code], pressed: false });
  heldKeys.clear();
});

// Mouse. The guest has a PS/2 mouse, which reports motion and not a position, so the page first takes hold
// of the pointer: a click on the monitor gives it to the guest, Esc or Ctrl+Alt+G takes it back.
let mouseButtons = 0;                 // bit 0 left, bit 1 right, bit 2 middle: the browser and PS/2 count alike
let mouseX = 0, mouseY = 0;           // motion not sent to the worker yet
let mouseWaiting = false;             // a send is already planned for the next frame

function setPointerCaptured(capture) {
  if (!canvas.requestPointerLock) return;     // a phone has no pointer to hold
  if (!capture) {
    document.exitPointerLock();
    return;
  }
  const asked = canvas.requestPointerLock();
  if (asked) asked.catch(() => {});   // refused, say right after an Esc: the next click asks again
}
function sendMouse() {
  worker.postMessage({ type: 'mouse', dx: mouseX, dy: mouseY, buttons: mouseButtons });
  mouseX = 0;
  mouseY = 0;
}
canvas.addEventListener('mousedown', event => {
  if (!machineStarted || crashed) return;
  event.preventDefault();
  if (touchedLately()) return;        // a finger's tap also arrives as a mouse click, it opens the keyboard instead
  // The click that gives the pointer away is not sent to the guest
  if (document.pointerLockElement !== canvas) {
    setPointerCaptured(true);
    return;
  }
  mouseButtons = event.buttons & 7;
  sendMouse();
});
canvas.addEventListener('mouseup', event => {
  if (document.pointerLockElement !== canvas) return;
  mouseButtons = event.buttons & 7;
  sendMouse();
});
canvas.addEventListener('mousemove', event => {
  if (document.pointerLockElement !== canvas) return;
  mouseX += event.movementX;
  mouseY += event.movementY;
  // One message a frame, however often the mouse reports
  if (mouseWaiting) return;
  mouseWaiting = true;
  requestAnimationFrame(() => {
    mouseWaiting = false;
    if (document.pointerLockElement === canvas && (mouseX !== 0 || mouseY !== 0)) sendMouse();
  });
});
canvas.addEventListener('contextmenu', event => event.preventDefault());    // the right button is the guest's

// On-screen keyboard, for phones and tablets. A browser only shows it while a text field has the focus,
// so the page keeps a field nobody sees (#soft-keys) and gives it the focus on a tap. Such a keyboard does
// not report keys, only the text they write, so the typing is worked out from how the field's text changes
// and sent as characters. The emulator presses the key that produces each one.
const SOFT_FILL = '_'.repeat(32);     // text kept in the field, so that Backspace always has something to delete
let softText = SOFT_FILL;             // what the field held after its last change
let lastTouch = -Infinity;            // when a finger last touched the monitor
const stickyKeys = new Set();         // Ctrl and Alt buttons of the key bar that are held for the next key

function touchedLately() {
  return performance.now() - lastTouch < 1000;
}
function refillSoftKeys() {
  softKeys.value = SOFT_FILL;
  softText = SOFT_FILL;
  softKeys.setSelectionRange(SOFT_FILL.length, SOFT_FILL.length);
}
function sendChar(code) {
  if (machineStarted && !crashed && code < 0x80) worker.postMessage({ type: 'char', code });
}
// Ctrl and Alt on the key bar stay down until the key they are meant for has been sent
function releaseStickyKeys() {
  for (const button of stickyKeys) {
    button.setAttribute('aria-pressed', 'false');
    worker.postMessage({ type: 'key', key: KEYS[button.dataset.key], pressed: false });
  }
  stickyKeys.clear();
}
// How much of the window the keyboard covers. The page itself is not resized for it on most phones,
// only the part of it that is visible, so without this the monitor would sit half under the keyboard.
function measureKeyboard() {
  const view = window.visualViewport;
  const typing = document.activeElement === softKeys;
  const covered = typing && view ? Math.max(0, window.innerHeight - view.height - view.offsetTop) : 0;
  document.documentElement.style.setProperty('--keys-height', Math.round(covered) + 'px');
}
if (window.visualViewport) {
  window.visualViewport.addEventListener('resize', measureKeyboard);
  window.visualViewport.addEventListener('scroll', measureKeyboard);
}

softKeys.addEventListener('focus', () => {
  refillSoftKeys();
  document.body.classList.add('typing');
  softBar.hidden = false;
  measureKeyboard();
});
softKeys.addEventListener('blur', event => {
  // A tap on the key bar must not close the keyboard
  if (event.relatedTarget instanceof Element && softBar.contains(event.relatedTarget)) {
    softKeys.focus();
    return;
  }
  if (machineStarted && !crashed) releaseStickyKeys();
  document.body.classList.remove('typing');
  softBar.hidden = true;
  measureKeyboard();
});
softKeys.addEventListener('input', event => {
  // What was taken off the end becomes Backspaces, what was added becomes characters.
  // A keyboard that corrects a word does both at once, and the guest then sees the same correction.
  const text = softKeys.value;
  let same = 0;
  while (same < softText.length && same < text.length && softText[same] === text[same]) same++;
  for (let i = softText.length; i > same; i--) sendChar(8);
  for (const ch of text.slice(same)) sendChar(ch === '\n' ? 13 : ch.charCodeAt(0));
  softText = text;
  if (machineStarted && !crashed) releaseStickyKeys();
  // Top the filler up again, but never under a word the keyboard is still composing
  if (!event.isComposing && (text.length < SOFT_FILL.length / 2 || text.length > SOFT_FILL.length * 4)) refillSoftKeys();
});
softKeys.addEventListener('compositionend', () => {
  if (softKeys.value.length < SOFT_FILL.length / 2 || softKeys.value.length > SOFT_FILL.length * 4) refillSoftKeys();
});

// The keyboard comes up from its button, or from a tap on the monitor
document.getElementById('keyboard').addEventListener('click', event => {
  event.currentTarget.blur();
  if (machineStarted && !crashed) softKeys.focus();    // must happen inside the tap, a phone refuses it later
});
canvas.addEventListener('touchstart', () => {
  lastTouch = performance.now();
}, { passive: true });
canvas.addEventListener('click', () => {
  if (machineStarted && !crashed && touchedLately()) softKeys.focus();
});

// Key bar. A press must leave the focus in the field, or the keyboard under the bar would close.
softBar.addEventListener('mousedown', event => event.preventDefault());
document.getElementById('soft-close').addEventListener('click', () => softKeys.blur());
for (const button of softBar.querySelectorAll('[data-key]')) {
  const key = KEYS[button.dataset.key];
  if ('sticky' in button.dataset) {
    button.addEventListener('click', () => {
      if (!machineStarted || crashed) return;
      const down = !stickyKeys.has(button);
      if (down) stickyKeys.add(button);
      else stickyKeys.delete(button);
      button.setAttribute('aria-pressed', String(down));
      worker.postMessage({ type: 'key', key, pressed: down });
    });
    continue;
  }
  // The others are down for as long as the finger is, so an arrow can be held
  let down = false;
  const set = pressed => {
    if (pressed === down || !machineStarted || crashed) return;
    down = pressed;
    worker.postMessage({ type: 'key', key, pressed });
    if (!pressed) releaseStickyKeys();
  };
  button.addEventListener('pointerdown', () => set(true));
  for (const type of ['pointerup', 'pointercancel', 'pointerleave']) button.addEventListener(type, () => set(false));
}

// Navbar: always there, except while the guest holds the pointer
document.addEventListener('pointerlockchange', () => {
  const captured = document.pointerLockElement === canvas;
  document.body.classList.toggle('captured', captured);
  if (captured && !speedMenu.hidden) setSpeedMenuOpen(false);
  if (!captured && machineStarted && !crashed) {
    // Forget held buttons, their release will never arrive here
    mouseButtons = 0;
    mouseX = 0;
    mouseY = 0;
    sendMouse();
  }
});

document.getElementById('alert-reload').addEventListener('click', () => location.reload());
// A script that fails outside the emulator's own abort path would otherwise leave a frozen screen and no word
window.addEventListener('error', event => {
  if (event.message) showAlert('Something went wrong', event.message, machineStarted);
});
window.addEventListener('unhandledrejection', event => {
  if (crashed) return;                // the crash alert is up already, this is a request it cut short
  showAlert('Something went wrong', String(event.reason), machineStarted);
});
