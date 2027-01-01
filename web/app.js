// SPDX-License-Identifier: GPL-2.0-or-later
// The page side of the web build: the drives and their images, the navbar, the log panel, alerts, keyboard and mouse.
// The emulator itself runs in a worker (worker.js) on a thread of its own, this file talks to it in messages.
'use strict';
const LOG_MAX_LINES = 1000;           // emulator messages kept for the log panel
const ALERT_LOG_LINES = 6;            // how many of the latest ones an alert quotes
// The emulator's own default is 33 MHz, which asks for 33 million guest instructions every second.
// A browser runs a few million, and a guest that waits on its timer then runs in slow motion.
const DEFAULT_MHZ = 16;               // clock speed of a first visit
const MHZ_KEY = 'open386.mhz';        // where the browser keeps the visitor's choice
// Sizes in bytes of the images a floppy drive takes: 1.44 MB, 1.2 MB, 720 KB, 360 KB (src/dev/fdc82077.c)
const FLOPPY_SIZES = [1474560, 1228800, 737280, 368640];
const HARD_DISK_MIN = 1008 * 512;     // the smallest image the emulator attaches as a hard disk, one cylinder
const SLOTS_SHOWN = 4;                // floppy slots the panel shows from the start
const SLOTS_MAX = 16;                 // and the most it grows to
const DROP_TITLE = 'Drop a floppy or hard disk image here, or click to choose one';

const canvas     = document.getElementById('canvas');
const dropzone   = document.getElementById('dropzone');
const dropTitle  = document.getElementById('drop-title');
const picker     = document.getElementById('picker');
const slotList   = document.getElementById('slots');
const diskName   = document.getElementById('disk-name');
const diskChoose = document.getElementById('disk-choose');
const diskRemove = document.getElementById('disk-remove');
const boot       = document.getElementById('boot');
const download   = document.getElementById('download');
const speed      = document.getElementById('speed');
const restart    = document.getElementById('restart');
const softKeys   = document.getElementById('soft-keys');
const softBar    = document.getElementById('soft-bar');
const logToggle  = document.getElementById('log-toggle');
const logPanel   = document.getElementById('log-panel');
const logBox     = document.getElementById('log');
const alertBox   = document.getElementById('alert');
const confirmBox = document.getElementById('confirm');

let ready = false;                    // the emulator is loaded and can take an image
let machineStarted = false;           // a machine is running in the worker, or was until it stopped
let machineStopped = false;           // that machine has stopped, until it is restarted
let crashed = false;                  // the emulator itself failed, only a reload helps
const slots = [];                     // the floppy slots in order: { name, path } of a stored image, null while empty
let inDrive = null;                   // number of the slot whose disk is in drive A, null while the drive is empty
let hardDisk = null;                  // { name, path } of the hard disk image, null without one
let floppyFirst = true;               // the boot order: drive A before the hard disk
let mhz = DEFAULT_MHZ;                // clock speed of the machine, or of the next one
let pickTarget = null;                // what the file chooser was opened for, see takeFiles
const waiting = [];                   // images given before the emulator finished loading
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
// One modal for everything that goes wrong. `fatal` offers a reload, because nothing else can be done,
// and `stopped` offers to restart the machine.
function showAlert(title, text, fatal, stopped) {
  document.getElementById('alert-title').textContent = title;
  document.getElementById('alert-text').textContent = text;
  // Quote what the emulator said during the action that failed
  const fresh = Math.min(logTotal - logMark, ALERT_LOG_LINES, logLines.length);
  const detail = document.getElementById('alert-detail');
  detail.textContent = fresh > 0 ? logLines.slice(-fresh).join('\n') : '';
  detail.hidden = fresh <= 0;
  document.getElementById('alert-reload').hidden = !fatal;
  document.getElementById('alert-restart').hidden = !stopped;
  setMenu(null);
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

// Navbar menus: each opens above its button, one at a time
const menus = Array.from(document.querySelectorAll('.menu-anchor'), anchor =>
  ({ button: anchor.querySelector('.icon-button'), panel: anchor.querySelector('.menu') }));
let openMenu = null;                  // the one of `menus` that is open

function menuOf(button) {
  return menus.find(menu => menu.button === button);
}
// Open one menu in place of whichever is open, null only closes
function setMenu(menu) {
  if (openMenu) {
    openMenu.panel.hidden = true;
    openMenu.button.setAttribute('aria-expanded', 'false');
  }
  const closing = openMenu && !menu;
  openMenu = menu;
  if (menu) {
    menu.panel.hidden = false;
    menu.button.setAttribute('aria-expanded', 'true');
    const first = menu.panel.querySelector('[aria-pressed="true"]') || menu.panel.querySelector('button:not(:disabled)');
    if (first) first.focus();
  } else if (closing && document.activeElement) {
    document.activeElement.blur();    // or keys typed for the guest would press a button again
  }
}
for (const menu of menus) {
  if (menu.button === download) continue;     // opens its menu only when there is a choice to make, further down
  menu.button.addEventListener('click', () => setMenu(openMenu === menu ? null : menu));
}
// A click anywhere else, or Esc, closes the menu without a choice
document.addEventListener('pointerdown', event => {
  if (openMenu && !event.target.closest('.menu-anchor')) setMenu(null);
});
document.addEventListener('keydown', event => {
  if (event.key !== 'Escape' || !openMenu) return;
  event.stopPropagation();            // this Esc was for the menu, not for the guest
  setMenu(null);
});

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
  if (confirmBox.open) confirmBox.close();
  showAlert('The emulator crashed', reason + ' Reload the page to start again.', true);
}
worker.onmessage = event => {
  const message = event.data;
  switch (message.type) {
    case 'ready':
      ready = true;
      setDropTitle(DROP_TITLE, false);
      for (const { files, target } of waiting.splice(0)) inTurn(() => takeFiles(files, target));
      break;
    case 'log':
      log(message.line);
      break;
    case 'stopped':
      // The last frame stays on screen behind the alert, the disks can still be downloaded
      machineStopped = true;
      showAlert('Machine stopped', stopReason(message.code) + ' Restart it to run again.', false, true);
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

// One change at a time: reading an image and asking the worker both take a while, and a second change
// that started in between would find the drives half way. Each runs when the one before it has finished.
let lastAction = Promise.resolve();
function inTurn(action) {
  const run = lastAction.then(action);
  lastAction = run.catch(() => {});   // a failure is reported by whoever waits on `run`, the next action still runs
  return run;
}
// A change to the drives from the navbar. The machine is built by the first one that leaves it something to boot.
function change(action) {
  return inTurn(async () => {
    if (crashed) {
      showAlert('The emulator crashed', 'It cannot take this change. Reload the page to start again.', true);
      return;
    }
    logMark = logTotal;
    await action();
    await start();
  });
}

// Everything that restarts a running machine asks first, because what the guest has not saved is lost with it.
// `what` says what is about to happen. Resolves to true when the restart may go ahead.
function confirmRestart(what) {
  if (!machineStarted || machineStopped) return Promise.resolve(true);    // nothing is running that could lose anything
  setMenu(null);
  if (document.pointerLockElement) document.exitPointerLock();
  document.getElementById('confirm-text').textContent = what + ' Anything the guest has not saved to a disk is lost.';
  return new Promise(resolve => {
    confirmBox.returnValue = 'cancel';        // what Esc leaves behind
    confirmBox.addEventListener('close', () => resolve(confirmBox.returnValue === 'restart'), { once: true });
    confirmBox.showModal();
  });
}
// The machine has just restarted
function restarted() {
  machineStopped = false;
  if (alertBox.open) alertBox.close();        // a "machine stopped" alert is answered by the restart
}

// Show the drives as they are now: the slots of the floppy panel, the hard disk panel, the download button, the title
function render() {
  // Slots: always an empty one after the last disk, so that there is room for the next
  let last = -1;
  slots.forEach((slot, index) => { if (slot) last = index; });
  const rows = Math.min(SLOTS_MAX, Math.max(SLOTS_SHOWN, last + 2));
  slotList.textContent = '';
  for (let index = 0; index < rows; index++) {
    const slot = slots[index];
    const row = document.createElement('li');
    row.className = 'row';
    const number = document.createElement('span');
    number.className = 'number';
    number.textContent = index + 1;
    const name = document.createElement('span');
    name.className = 'name';
    name.textContent = slot ? slot.name : 'Empty';
    row.append(number, name);
    if (!slot) {
      name.classList.add('empty');
      row.append(rowButton('Choose…', 'Choose an image for slot ' + (index + 1), () => pick(index)));
    } else if (index === inDrive) {
      row.classList.add('in-drive');
      const note = document.createElement('small');
      note.textContent = 'In drive A';
      name.append(note);
      row.append(rowButton('Eject', 'Take "' + slot.name + '" out of drive A', () => change(() => insert(null))));
    } else {
      row.append(rowButton('Insert', 'Put "' + slot.name + '" in drive A', () => {
        setMenu(null);                // the guest is waiting for this disk, and for the key that says it is in
        change(() => insert(index));
      }));
    }
    if (slot) {
      const remove = rowButton('×', 'Remove "' + slot.name + '" from slot ' + (index + 1), () => change(() => removeSlot(index)));
      remove.classList.add('remove');
      row.append(remove);
    }
    slotList.append(row);
  }

  diskName.textContent = hardDisk ? hardDisk.name : 'No hard disk';
  diskName.classList.toggle('empty', !hardDisk);
  diskChoose.textContent = hardDisk ? 'Replace…' : 'Choose…';
  diskRemove.hidden = !hardDisk;

  download.disabled = images().length === 0;
  restart.disabled = !machineStarted;
  const booted = inDrive !== null ? slots[inDrive] : hardDisk;
  document.title = booted ? booted.name + ' - open386' : 'open386';
}
function rowButton(text, label, onClick) {
  const button = document.createElement('button');
  button.type = 'button';
  button.className = 'row-button';
  button.textContent = text;
  button.setAttribute('aria-label', label);
  button.addEventListener('click', onClick);
  return button;
}

// Build the machine and boot it, once there is a disk it could boot from
async function start() {
  if (machineStarted || crashed || (inDrive === null && !hardDisk)) return;
  const floppy = inDrive !== null ? slots[inDrive] : null;
  setDropTitle('Starting "' + (floppy || hardDisk).name + '"…', true);
  const answer = await ask('start', { floppy: floppy && floppy.path, disk: hardDisk && hardDisk.path, floppyFirst, mhz });
  if (!answer.ok) {
    // Leave nothing behind that the next change would try to start with again
    const had = hardDisk;
    inDrive = null;
    if (had) {
      hardDisk = null;
      await ask('discard', { path: had.path });
    }
    setDropTitle(DROP_TITLE, false);
    render();
    showAlert('Could not start', 'The emulator did not start with these images. Drive A is empty again' + (had ? ' and the hard disk is removed' : '') + ', insert a disk to try again.', false);
    return;
  }
  machineStarted = true;
  dropzone.hidden = true;             // from here on the stage is the guest's monitor
  render();
}
// Keep the images of floppy disks in free slots, from slot `from` on. Gives the first slot it filled, null for none.
async function fillSlots(files, from) {
  let first = null;
  for (const file of files) {
    let index = from;
    while (index < SLOTS_MAX && slots[index]) index++;
    if (index === SLOTS_MAX) index = slots.findIndex((slot, at) => at < from && !slot);    // none after it: the first free one before
    if (index < 0) {
      showAlert('No free slot', 'All ' + SLOTS_MAX + ' floppy slots hold a disk. Remove one to make room for "' + file.name + '".', false);
      break;
    }
    const bytes = await file.arrayBuffer();
    slots[index] = { name: file.name, path: (await ask('store', { bytes, kind: 'floppy' }, [bytes])).path };
    if (first === null) first = index;
    render();
  }
  return first;
}
// Change the disk in drive A for the one in a slot, null leaves the drive empty. The machine keeps running.
async function insert(index) {
  if (machineStarted) {
    const answer = await ask('insert', { path: index === null ? null : slots[index].path });
    if (!answer.ok) {
      const kept = inDrive !== null ? ' "' + slots[inDrive].name + '" is still in the drive.' : '';
      showAlert('Could not insert', '"' + slots[index].name + '" was not accepted as a floppy image.' + kept, false);
      return;
    }
  }
  inDrive = index;
  render();
}
// Empty a slot. Its image is forgotten, with everything the guest wrote to it.
async function removeSlot(index) {
  if (inDrive === index) await insert(null);
  await ask('discard', { path: slots[index].path });
  slots[index] = null;
  render();
}
// Attach an image as the hard disk in place of the one there is, null only removes that one.
// The BIOS looks for a hard disk while it starts, so a running machine restarts.
async function setHardDisk(file) {
  const what = file ? 'Attaching "' + file.name + '" as the hard disk restarts the machine.'
                    : 'Removing the hard disk restarts the machine, and discards what the guest wrote to "' + hardDisk.name + '".';
  if (!(await confirmRestart(what))) return;
  let path = null;
  if (file) {
    diskName.textContent = 'Reading "' + file.name + '"…';
    let bytes;
    try {
      bytes = await file.arrayBuffer();
    } catch (error) {
      render();
      showAlert('Could not read', '"' + file.name + '" could not be read into memory, it may be too large for this tab.', false);
      return;
    }
    path = (await ask('store', { bytes, kind: 'disk' }, [bytes])).path;
  }
  if (machineStarted) {
    const answer = await ask('disk', { path });
    if (!answer.ok) {
      // The worker has put the hard disk that was attached back, without restarting
      await ask('discard', { path });
      render();
      showAlert('Could not attach', '"' + file.name + '" was not accepted as a hard disk image.' + (hardDisk ? ' "' + hardDisk.name + '" is still attached.' : ''), false);
      return;
    }
    restarted();
  }
  if (hardDisk) await ask('discard', { path: hardDisk.path });
  hardDisk = file ? { name: file.name, path } : null;
  render();
}

// Images from a drop or the file chooser. `target` says where they go: the number of a slot for floppy disks
// kept from that slot on, 'disk' for the hard disk, and null to tell by size, the way a drop on the window does:
// an image as large as a floppy goes in a slot and into drive A, a larger one becomes the hard disk.
async function takeFiles(files, target) {
  if (crashed) {
    showAlert('The emulator crashed', 'It cannot take another disk. Reload the page to start again.', true);
    return;
  }
  if (!ready) {                       // still loading: start as soon as it can
    waiting.push({ files, target });
    setDropTitle('Loading the emulator, "' + files[0].name + '" starts when it is ready…', true);
    return;
  }
  logMark = logTotal;
  const floppies = [], refused = [];
  let disk = null;
  for (const file of files) {
    if (target === 'disk') {
      if (file.size >= HARD_DISK_MIN && !disk) disk = file;
      else refused.push(file);
    } else if (FLOPPY_SIZES.includes(file.size)) {
      floppies.push(file);
    } else if (target === null && file.size >= HARD_DISK_MIN && !disk) {
      disk = file;
    } else {
      refused.push(file);
    }
  }
  const first = await fillSlots(floppies, target === null ? 0 : target);
  // A dropped disk goes straight into the drive. One put in a slot waits there, unless the drive is empty.
  if (first !== null && (target === null || inDrive === null)) await insert(first);
  if (disk) await setHardDisk(disk);
  await start();
  if (refused.length > 0) {
    const names = refused.map(file => '"' + file.name + '"').join(', ');
    const rule = target === 'disk' ? 'A hard disk image is at least 504 KB, and the machine has one hard disk.'
               : target !== null   ? 'A floppy image is exactly 360 KB, 720 KB, 1.2 MB or 1.44 MB.'
               : 'A floppy image is exactly 360 KB, 720 KB, 1.2 MB or 1.44 MB. A larger image is taken as the hard disk, and the machine has one.';
    showAlert('Not a disk image', names + (refused.length > 1 ? ' were' : ' was') + ' not taken. ' + rule, false);
  }
}
// Open the file chooser for a target of takeFiles
function pick(target) {
  pickTarget = target;
  picker.multiple = target !== 'disk';
  picker.click();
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
  const files = Array.from(event.dataTransfer.files);
  if (files.length > 0) inTurn(() => takeFiles(files, null));
});

// Clicking the empty stage, or Enter / Space on it, opens the file chooser instead
dropzone.addEventListener('click', () => pick(null));
dropzone.addEventListener('keydown', event => {
  if (event.key === 'Enter' || event.key === ' ') {
    event.preventDefault();
    pick(null);
  }
});
picker.addEventListener('change', () => {
  const files = Array.from(picker.files);
  picker.value = '';                  // so choosing the same file again still fires
  if (files.length > 0) inTurn(() => takeFiles(files, pickTarget));
});
diskChoose.addEventListener('click', () => pick('disk'));
diskRemove.addEventListener('click', () => change(() => setHardDisk(null)));

// Download: the current state of an image, with everything the guest has written to it so far.
// With one image the button downloads it, with more it opens a menu to choose from.
function images() {
  const list = [];
  slots.forEach((slot, index) => {
    if (slot) list.push({ label: 'Floppy ' + (index + 1) + (index === inDrive ? ', in drive A' : ''), name: slot.name, path: slot.path });
  });
  if (hardDisk) list.push({ label: 'Hard disk', name: hardDisk.name, path: hardDisk.path });
  return list;
}
async function downloadImage(image) {
  const { bytes } = await ask('download', { path: image.path });
  const url = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
  const link = document.createElement('a');
  link.href = url;
  link.download = image.name;
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}
download.addEventListener('click', () => {
  const menu = menuOf(download);
  const list = images();
  if (openMenu === menu) {
    setMenu(null);
    return;
  }
  if (list.length === 1) {
    download.blur();
    setMenu(null);
    inTurn(() => downloadImage(list[0]));
    return;
  }
  menu.panel.textContent = '';
  for (const image of list) {
    const choice = document.createElement('button');
    choice.type = 'button';
    choice.className = 'choice';
    const label = document.createElement('small');
    label.textContent = image.label;
    choice.append(image.name, label);
    choice.addEventListener('click', () => {
      setMenu(null);
      inTurn(() => downloadImage(image));
    });
    menu.panel.append(choice);
  }
  setMenu(menu);
});

// Boot order: which drive the BIOS tries first, the -boot of the machine. The other one is its fallback.
const bootChoices = Array.from(document.querySelectorAll('#boot-menu .choice'));
function showBoot() {
  boot.textContent = floppyFirst ? 'Boot A:' : 'Boot C:';
  for (const choice of bootChoices) choice.setAttribute('aria-pressed', String((choice.dataset.boot === 'floppy') === floppyFirst));
}
async function setBoot(first) {
  if (first === floppyFirst) return;
  if (!(await confirmRestart('Booting from the ' + (first ? 'floppy drive' : 'hard disk') + ' first restarts the machine.'))) return;
  if (machineStarted) {
    const answer = await ask('boot', { floppyFirst: first });
    if (!answer.ok) {
      showAlert('Could not change the boot order', 'The emulator did not accept it.', false);
      return;
    }
    restarted();
  }
  floppyFirst = first;
  showBoot();
}
for (const choice of bootChoices) {
  choice.addEventListener('click', () => {
    setMenu(null);
    change(() => setBoot(choice.dataset.boot === 'floppy'));
  });
}

// Clock speed: the -mhz of the machine. It is kept for the next visit, and a machine that is running
// restarts with it, because its timer and clock chips cannot change speed half way.
const speedChoices = Array.from(document.querySelectorAll('#speed-menu .choice'));
function showSpeed() {
  speed.textContent = mhz + ' MHz';
  for (const choice of speedChoices) choice.setAttribute('aria-pressed', String(Number(choice.dataset.mhz) === mhz));
}
async function setSpeed(value) {
  if (value === mhz) return;
  if (!(await confirmRestart('Changing the clock speed to ' + value + ' MHz restarts the machine.'))) return;
  if (machineStarted) {
    const answer = await ask('speed', { mhz: value });
    if (!answer.ok) {
      showAlert('Could not change the speed', 'The emulator did not accept ' + value + ' MHz.', false);
      return;
    }
    restarted();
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
for (const choice of speedChoices) {
  choice.addEventListener('click', () => {
    setMenu(null);
    change(() => setSpeed(Number(choice.dataset.mhz)));
  });
}

// Restart: the machine's reset button. It boots again from its boot drive, with the disks as they are now.
async function restartMachine() {
  if (!machineStarted) return;
  if (!(await confirmRestart('The machine starts again from its boot drive.'))) return;
  const answer = await ask('restart');
  if (!answer.ok) {
    showAlert('Could not restart', 'The emulator did not restart the machine.', false);
    return;
  }
  restarted();
}
restart.addEventListener('click', () => {
  restart.blur();                     // or Space and Enter typed for the guest would press it again
  change(restartMachine);
});
document.getElementById('alert-restart').addEventListener('click', () => {
  alertBox.close();
  change(restartMachine);
});

showBoot();
showSpeed();
render();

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
    // A press belongs to the page while an alert or a menu is open, or one of its buttons has focus
    if (alertBox.open || confirmBox.open || openMenu) return;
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
  if (captured) setMenu(null);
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
