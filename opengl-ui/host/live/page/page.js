// ProsperoTV - The live preview's page: shows the pictures, sends the controller.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
//
// To the server: "pad <number> <buttons> <l2> <r2> <left x> <left y> <right x> <right y>" with all
// that is down now, "drawn" after each picture, "text <request> <typed>" and "cancel <request>".
// From it: JSON about the on-screen keyboard, and pictures: the number of the last pad message
// they show (4 bytes, little endian), then a JPEG.
"use strict";

// name, the console's button bit, the keys (as event.key, lower case), the standard gamepad's
// button numbers. The first key is the one shown.
const BUTTONS = [
  ["Up", 0x10, ["arrowup"], [12], "↑"],
  ["Down", 0x40, ["arrowdown"], [13], "↓"],
  ["Left", 0x80, ["arrowleft"], [14], "←"],
  ["Right", 0x20, ["arrowright"], [15], "→"],
  ["Cross", 0x4000, ["enter", " "], [0], "Enter / Space"],
  ["Circle", 0x2000, ["escape", "backspace"], [1], "Esc / Backspace"],
  ["Square", 0x8000, ["f"], [2], "F"],
  ["Triangle", 0x1000, ["t"], [3], "T"],
  ["L1", 0x400, ["q"], [4], "Q"],
  ["R1", 0x800, ["e"], [5], "E"],
  ["L2", 0x100, ["1", "pageup"], [6], "1 / Page Up"],
  ["R2", 0x200, ["3", "pagedown"], [7], "3 / Page Down"],
  ["Options", 0x8, ["o"], [9], "O"],
  ["Touchpad", 0x100000, ["p"], [8, 17], "P"],
  ["L3", 0x2, ["l"], [10], "L"],
  ["R3", 0x4, ["g"], [11], "G"],
].map(([name, bit, keys, pad, label]) => ({ name, bit, keys, pad, label }));
const L2 = 0x100, R2 = 0x200;

const element = (id) => document.getElementById(id);
const canvas = element("screen"), context = canvas.getContext("2d", { alpha: false });
const dialog = element("keyboard"), field = element("text");

let socket = null, keyboard = null;
let number = 0, sent = "", sentAt = 0, sentButtons = 0;
const waiting = new Map(); // pad message number -> when it was sent
let pictures = [], delays = [];

// ---- the controller ----

const keysDown = new Map(); // event.code -> button bit
const pointers = new Map(); // pointer id -> button bit
const NEUTRAL = { buttons: 0, l2: 0, r2: 0, axes: [128, 128, 128, 128] };
let gamepad = NEUTRAL;

function send(text) {
  if (socket?.readyState === WebSocket.OPEN) socket.send(text);
}

function sendPad() {
  let { buttons, l2, r2, axes } = keyboard ? NEUTRAL : gamepad;
  for (const held of [keysDown, pointers]) for (const bit of held.values()) buttons |= bit;
  if (buttons & L2) l2 = Math.max(l2, 255);
  if (buttons & R2) r2 = Math.max(r2, 255);
  const state = [buttons, l2, r2, ...axes].join(" ");
  const held = state !== "0 0 0 128 128 128 128";
  const now = performance.now();
  // What is held is said again twice a second: the server lets go of what it no longer hears.
  if (state === sent && !(held && now - sentAt > 500)) return;
  if (state !== sent) {
    ++number;
    // Letting go changes no picture by itself: only a press is timed.
    if (buttons & ~sentButtons) waiting.set(number, now);
    sentButtons = buttons;
    for (const button of BUTTONS)
      button.element.classList.toggle("down", (buttons & button.bit) !== 0);
  }
  sent = state;
  sentAt = now;
  send(`pad ${number} ${state}`);
}

function letGo() {
  keysDown.clear();
  pointers.clear();
  gamepad = NEUTRAL;
  sendPad();
}

// The key's own letter first, its place on the keyboard when that letter is not one of ours
// (another alphabet, or digits that need Shift).
function buttonFor(event) {
  const place = event.code.replace(/^(Key|Digit)/, "").toLowerCase();
  const by = (key) => BUTTONS.find((button) => button.keys.includes(key));
  return by(event.key.toLowerCase()) ?? by(place);
}

addEventListener("keydown", (event) => {
  if (keyboard || event.ctrlKey || event.metaKey || event.altKey || event.isComposing) return;
  const button = buttonFor(event);
  if (!button) return;
  event.preventDefault();
  if (event.repeat || keysDown.has(event.code)) return; // the interface repeats by itself
  keysDown.set(event.code, button.bit);
  sendPad();
});
addEventListener("keyup", (event) => {
  // macOS sends no keyup for keys let go while Command is down.
  if (event.key === "Meta") keysDown.clear();
  if (keysDown.delete(event.code) || event.key === "Meta") sendPad();
});
addEventListener("blur", letGo);
document.addEventListener("visibilitychange", () => document.hidden && letGo());

for (const button of BUTTONS) {
  const view = document.createElement("button");
  const key = document.createElement("kbd");
  view.type = "button";
  view.tabIndex = -1; // the keys do the same
  key.textContent = button.label;
  view.append(button.name, key);
  view.addEventListener("pointerdown", (event) => {
    event.preventDefault();
    view.setPointerCapture(event.pointerId);
    pointers.set(event.pointerId, button.bit);
    sendPad();
  });
  for (const end of ["pointerup", "pointercancel", "lostpointercapture"])
    view.addEventListener(end, (event) => pointers.delete(event.pointerId) && sendPad());
  view.addEventListener("contextmenu", (event) => event.preventDefault());
  button.element = view;
  element("keys").append(view);
}

function readGamepad() {
  const pads = [...(navigator.getGamepads?.() ?? [])].filter((pad) => pad?.connected);
  const pad = pads.find((one) => one.mapping === "standard");
  element("pad").textContent = pad
    ? "Controller connected"
    : pads.length ? "This controller's layout is not known to the browser" : "";
  if (!pad || !document.hasFocus()) return NEUTRAL;
  const value = (index) => pad.buttons[index]?.value ?? 0;
  let buttons = 0;
  for (const { bit, pad: places } of BUTTONS)
    // L2 and R2 are what their travel says, as on the console.
    if (bit !== L2 && bit !== R2 && places.some((place) => pad.buttons[place]?.pressed))
      buttons |= bit;
  // Steps of 4 of 255, and still in the middle: a stick at rest is never quite still.
  const axes = [0, 1, 2, 3].map((index) => {
    const at = pad.axes[index] ?? 0;
    return Math.abs(at) < 0.1 ? 128 : Math.min(255, Math.round((at + 1) * 31.875) * 4);
  });
  return { buttons, l2: Math.round(value(6) * 255), r2: Math.round(value(7) * 255), axes };
}

function everyFrame() {
  gamepad = readGamepad();
  sendPad();
  requestAnimationFrame(everyFrame);
}
requestAnimationFrame(everyFrame);

// ---- the on-screen keyboard ----

function showKeyboard(request) {
  if (request?.id === keyboard?.id) return;
  keyboard = request;
  if (!request) {
    if (dialog.open) dialog.close();
    return;
  }
  keysDown.clear();
  pointers.clear();
  sendPad();
  element("title").textContent = request.title;
  field.type = request.password ? "password" : "text";
  field.placeholder = request.placeholder;
  field.value = request.text;
  if (!dialog.open) dialog.showModal();
  field.focus();
  field.select();
}

// The dialog stays until the server says the request is over.
function finishTyping(text) {
  if (!keyboard) return;
  send(text === null ? `cancel ${keyboard.id}` : `text ${keyboard.id} ${text}`);
}
// The press that asked for the keyboard may still be down: its repeats are not an answer.
field.addEventListener("keydown", (event) => event.key === "Enter" && event.repeat &&
  event.preventDefault());
// Characters as the console counts them; maxlength would count some of them twice.
field.addEventListener("input", (event) => {
  if (!event.isComposing && [...field.value].length > keyboard?.max)
    field.value = [...field.value].slice(0, keyboard.max).join("");
});
element("typing").addEventListener("submit", (event) => {
  event.preventDefault();
  finishTyping(field.value);
});
element("cancel").addEventListener("click", () => finishTyping(null));
dialog.addEventListener("cancel", (event) => {
  event.preventDefault();
  finishTyping(null);
});

// ---- the pictures ----

async function draw(data) {
  const seen = new DataView(data).getUint32(0, true);
  try {
    const image = await createImageBitmap(new Blob([new Uint8Array(data, 4)], { type: "image/jpeg" }));
    if (canvas.width !== image.width || canvas.height !== image.height) {
      canvas.width = image.width;
      canvas.height = image.height;
    }
    context.drawImage(image, 0, 0);
    image.close();
  } finally {
    send("drawn");
  }
  const now = performance.now();
  pictures.push(now);
  for (const [message, at] of waiting) {
    if (message > seen) break;
    if (now - at < 1000) delays.push(now - at);
    waiting.delete(message);
  }
}

setInterval(() => {
  const now = performance.now();
  pictures = pictures.filter((at) => now - at < 1000);
  delays = delays.slice(-20);
  const middle = [...delays].sort((a, b) => a - b)[delays.length >> 1];
  element("speed").textContent = `${pictures.length} pictures/s` +
    (middle === undefined ? "" : ` · ${Math.round(middle)} ms from button to picture`);
}, 500);

let drawing = Promise.resolve();
function connect() {
  const scheme = location.protocol === "https:" ? "wss" : "ws";
  const mine = new WebSocket(`${scheme}://${location.host}/live`);
  mine.binaryType = "arraybuffer";
  socket = mine;
  mine.onopen = () => {
    element("state").textContent = "Connected";
    element("state").classList.remove("off");
    waiting.clear();
    sent = "";
    sendPad();
  };
  mine.onmessage = (event) => {
    if (typeof event.data === "string") showKeyboard(JSON.parse(event.data).keyboard);
    else drawing = drawing.then(() => draw(event.data)).catch(console.error); // in their order
  };
  mine.onclose = () => {
    element("state").textContent = "Not connected: start tools/host-live.sh again. Retrying…";
    element("state").classList.add("off");
    showKeyboard(null);
    setTimeout(connect, 1000);
  };
}
connect();
