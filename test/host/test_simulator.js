const fs = require('fs');
const path = require('path');

const htmlPath = path.join(__dirname, '../../display_previewer.html');
const html = fs.readFileSync(htmlPath, 'utf8');
const scriptMatch = html.match(/<script>([\s\S]*?)<\/script>/);

if (!scriptMatch) {
  console.error('No script tag found in HTML!');
  process.exit(1);
}

const script = scriptMatch[1];

const elements = {};
const jsdom = {
  document: {
    getElementById: (id) => {
      if (!elements[id]) {
        elements[id] = {
          getContext: () => ({
            createImageData: () => ({ data: new Uint8Array(250 * 122 * 4) }),
            putImageData: () => {},
            fillRect: () => {},
            drawFastHLine: () => {},
            drawFastVLine: () => {},
            drawImage: () => {},
            getImageData: () => ({ data: new Uint8Array(60 * 88 * 4) })
          }),
          classList: { add: () => {}, remove: () => {}, toggle: () => {} },
          addEventListener: () => {},
          appendChild: () => {},
          getBoundingClientRect: () => ({ left: 0, top: 0, width: 180, height: 264 }),
          style: {},
          querySelectorAll: () => [],
          innerText: '',
          dataset: {}
        };
      }
      return elements[id];
    },
    querySelectorAll: () => [],
    addEventListener: () => {},
    createElement: () => ({
      getContext: () => ({
        drawImage: () => {},
        getImageData: () => ({ data: new Uint8Array(60 * 88 * 4) })
      }),
      classList: { add: () => {}, remove: () => {}, toggle: () => {} },
      addEventListener: () => {},
      appendChild: () => {},
      style: {}
    })
  },
  window: {
    addEventListener: () => {},
    AudioContext: function() {
      return {
        createOscillator: () => ({ connect: () => {}, start: () => {}, stop: () => {} }),
        createGain: () => ({ gain: { setValueAtTime: () => {}, exponentialRampToValueAtTime: () => {} }, connect: () => {} }),
        createBiquadFilter: () => ({ connect: () => {} }),
        destination: {},
        currentTime: 0
      };
    }
  },
  navigator: { clipboard: { writeText: () => {} } },
  performance: { now: () => Date.now() },
  setInterval: () => {},
  setTimeout: () => {}
};

const screens = [
  'home', 'banner', 'auth', 'qr', 'gift', 'menu_root', 'menu_games', 'menu_tools',
  'menu_card', 'menu_time', 'menu_net', 'menu_sys', 'menu_ttt', 'settings',
  'game_2048', 'game_snake', 'game_ttt', 'game_ttt2', 'game_life', 'game_soko',
  'game_picross', 'game_dungeon', 'game_simon', 'game_dice', 'game_hilo',
  'clock', 'stopwatch', 'timer', 'music', 'sysinfo', 'hwinfo', 'battadv',
  'net', 'setup', 'pair', 'i2c', 'pipeline', 'project', 'task', 'sync', 'fwup'
];

const buttons = ['HOME', 'LEFT', 'UP', 'DOWN', 'RIGHT'];

const testCode = script + `
console.log("-> Testing rendering of all " + screens.length + " screens:");
for (let s of screens) {
  state.screen = s;
  if (s.startsWith('menu_')) state.menuId = s.replace('menu_', '');
  updateSimulation();
  console.log("   [PASS] " + s);
}

console.log("-> Testing button clicks and holds across all screens:");
for (let s of screens) {
  state.screen = s;
  if (s.startsWith('menu_')) state.menuId = s.replace('menu_', '');
  for (let b of buttons) {
    handleButton(b, false);
    handleButton(b, true);
  }
}
console.log("   [PASS] All button handlers tested.");
`;

try {
  const fn = new Function('document', 'window', 'navigator', 'performance', 'setInterval', 'setTimeout', 'screens', 'buttons', testCode);
  fn(jsdom.document, jsdom.window, jsdom.navigator, jsdom.performance, jsdom.setInterval, jsdom.setTimeout, screens, buttons);
  console.log('\n🎉 ALL 41 SCREENS AND CONTROLS PASSED 100% CLEANLY!');
} catch (err) {
  console.error('❌ Test failed:', err);
  process.exit(1);
}
