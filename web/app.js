// SPDX-License-Identifier: GPL-2.0-or-later
// The page side of the web build: mounting images, the navbar, the log panel and alerts.
// library.js is the other direction, the calls the emulator makes into this file.
'use strict';
const LOG_MAX_LINES = 1000;           // emulator messages kept for the log panel
const ALERT_LOG_LINES = 6;            // how many of the latest ones an alert quotes
// The emulator's own default is 33 MHz, which asks for 33 million guest instructions every second.
// A browser runs a few million, and a guest that waits on its timer then runs in slow motion.
const DEFAULT_MHZ = 4;                // clock speed of a first visit
const MHZ_KEY = 'open386.mhz';        // where the browser keeps the visitor's choice

const canvas    = document.getElementById('canvas');
const dropzone  = document.getElementById('dropzone');
const dropTitle = document.getElementById('drop-title');
const picker    = document.getElementById('picker');
const download  = document.getElementById('download');
const speed     = document.getElementById('speed');
const speedMenu = document.getElementById('speed-menu');
const logToggle = document.getElementById('log-toggle');
const logPanel  = document.getElementById('log-panel');
const logBox    = document.getElementById('log');
const alertBox  = document.getElementById('alert');

let ready = false;                    // the emulator is loaded and can take an image
let machineStarted = false;           // set by the emulator once a machine is running
let crashed = false;                  // the emulator itself failed, only a reload helps
let imageName = null;                 // name of the mounted file, reused for the download
let imagePath = null;                 // where that image is in the emulator's in-memory file system
let imageSerial = 0;                  // every mounted image gets a path of its own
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

// The emulator's loader (open386.js) reads this object when it starts
var Module = {
  canvas,
  print: log,
  printErr: log,
  onRuntimeInitialized() {
    ready = true;
    setDropTitle('Drop a floppy image here, or click to choose one', false);
    if (waitingFile) mount(waitingFile);
  },
  // The next two are called from src/main.c, through web/library.js
  onMachineStarted() {
    machineStarted = true;
  },
  onMachineStopped(code) {
    // The last frame stays on screen behind the alert, the disk can still be downloaded
    showAlert('Machine stopped', stopReason(code) + ' Mount a floppy image to start again.', false);
  },
  onAbort(reason) {
    crashed = true;
    showAlert('The emulator crashed', String(reason || 'It stopped unexpectedly.') + ' Reload the page to start again.', true);
  },
};

// Copy a file into the emulator's file system, which is where it opens images from
async function storeImage(file) {
  const path = '/floppy' + (++imageSerial) + '.img';
  Module.FS.writeFile(path, new Uint8Array(await file.arrayBuffer()));
  return path;
}
function imageMounted(file, path) {
  if (imagePath) Module.FS.unlink(imagePath);     // the previous disk is gone with its unsaved changes
  imagePath = path;
  imageName = file.name;
  download.disabled = false;
  document.title = file.name + ' - open386';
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
  if (!machineStarted) setDropTitle('Starting "' + file.name + '"…', true);
  const path = await storeImage(file);

  if (!machineStarted) {
    // main either reports a running machine through onMachineStarted, or gives up and says why in the log
    Module.callMain(['-fda', path, '-display', 'sdl', '-mhz', String(mhz)]);
    if (!machineStarted) {
      Module.FS.unlink(path);
      setDropTitle('Drop a floppy image here, or click to choose one', false);
      showAlert('Could not start', '"' + file.name + '" was not accepted as a floppy image. Try another one.', false);
      return;
    }
    dropzone.hidden = true;           // from here on the stage is the guest's monitor
  } else if (Module.ccall('open386_web_mount', 'number', ['string', 'number'], [path, 1]) !== 0) {
    // Refused: the drive is empty now, so put the disk that was in it back, without restarting
    Module.FS.unlink(path);
    Module.ccall('open386_web_mount', 'number', ['string', 'number'], [imagePath, 0]);
    showAlert('Could not mount', '"' + file.name + '" was not accepted as a floppy image. "' + imageName + '" is still in the drive.', false);
    return;
  }
  imageMounted(file, path);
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

download.addEventListener('click', () => {
  download.blur();
  // The current state of the disk, with everything the guest has written so far
  const bytes = Module.FS.readFile(imagePath);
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
function setSpeed(value) {
  if (value === mhz) return;
  if (machineStarted && !crashed) {
    logMark = logTotal;
    if (Module.ccall('open386_web_set_mhz', 'number', ['number'], [value]) !== 0) {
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

// Log panel. The monitor's box changes with it, and the emulator only re-measures on a window resize.
function setLogOpen(open) {
  logPanel.hidden = !open;
  document.body.classList.toggle('log-open', open);
  logToggle.setAttribute('aria-pressed', String(open));
  const tip = open ? 'Hide the emulator log' : 'Show the emulator log';
  logToggle.dataset.tip = tip;
  logToggle.setAttribute('aria-label', tip);
  if (open) renderLog();
  window.dispatchEvent(new Event('resize'));
}
logToggle.addEventListener('click', () => {
  logToggle.blur();
  setLogOpen(logPanel.hidden);
});
document.getElementById('log-close').addEventListener('click', () => setLogOpen(false));

// Navbar: always there, except while the guest holds the pointer (a click on the monitor gives it, Esc takes it back)
document.addEventListener('pointerlockchange', () => {
  document.body.classList.toggle('captured', document.pointerLockElement !== null);
  if (document.pointerLockElement && !speedMenu.hidden) setSpeedMenuOpen(false);
});

document.getElementById('alert-reload').addEventListener('click', () => location.reload());
// A script that fails outside the emulator's own abort path would otherwise leave a frozen screen and no word
window.addEventListener('error', event => {
  if (event.message) showAlert('Something went wrong', event.message, machineStarted);
});
window.addEventListener('unhandledrejection', event => {
  showAlert('Something went wrong', String(event.reason), machineStarted);
});
