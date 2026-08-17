#!/usr/bin/env python3
import os
import sys
import json
import re

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FONT_DIR = os.path.join(ROOT, 'include', 'fonts')

ALIASES = {
    'F_BANNER': 'Aftika_Bold20pt7b',
    'F_NAME12': 'Aftika_Bold12pt7b',
    'F_NAME11': 'Aftika_Bold11pt7b',
    'F_NAME10': 'Aftika_Bold10pt7b',
    'F_BOLD8': 'Aftika_Bold8pt7b',
    'F_HEAD': 'Aftika_SemiBold9pt7b',
    'F_BODY': 'Aftika_Regular9pt7b',
    'F_MICRO5': 'Micro5x7',
}

fonts = {}

for alias, symbol in ALIASES.items():
    path = None
    for name in os.listdir(FONT_DIR):
        if name.startswith(symbol) or name[:-2] == symbol or symbol in open(os.path.join(FONT_DIR, name), encoding='utf8', errors='ignore').read(4000):
            path = os.path.join(FONT_DIR, name)
            break
    if not path:
        continue
    src = open(path, encoding='utf8').read()
    
    m_bm = re.search(r'uint8_t\s+' + re.escape(symbol) + r'Bitmaps\[\]\s*(?:PROGMEM\s*)?=\s*\{(.*?)\};', src, re.S)
    bm_bytes = [int(x, 0) for x in re.findall(r'0x[0-9A-Fa-f]+|\d+', m_bm.group(1))]
    
    m_gl = re.search(r'GFXglyph\s+' + re.escape(symbol) + r'Glyphs\[\]\s*(?:PROGMEM\s*)?=\s*\{(.*?)\};', src, re.S)
    gl_body = re.sub(r'//[^\n]*', '', m_gl.group(1))
    gl_body = re.sub(r'/\*.*?\*/', '', gl_body, flags=re.S)
    rows = re.findall(r'\{([^{}]*)\}', gl_body)
    glyphs = []
    for r in rows:
        nums = [int(x, 0) for x in re.findall(r'-?\d+', r)]
        if len(nums) >= 6:
            glyphs.append({
                'o': nums[0],
                'w': nums[1],
                'h': nums[2],
                'a': nums[3],
                'x': nums[4],
                'y': nums[5]
            })
            
    m_font = re.search(r'GFXfont\s+' + re.escape(symbol) + r'\s*(?:PROGMEM\s*)?=\s*\{(.*?)\};', src, re.S)
    fnums = re.findall(r'0x[0-9A-Fa-f]+|\d+', m_font.group(1))
    first, last, yAdv = (int(x, 0) for x in fnums[-3:])
    
    fonts[alias] = {
        'first': first,
        'last': last,
        'yAdv': yAdv,
        'bm': bm_bytes,
        'gl': glyphs
    }

font_json = json.dumps(fonts)

HTML_HEAD = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Onetap Labs Id — E-Paper Badge Simulator & Studio</title>
<link rel="preconnect" href="https://fonts.googleapis.com">
<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>
<link href="https://fonts.googleapis.com/css2?family=SF+Pro+Display:wght@400;500;600;700&family=JetBrains+Mono:wght@400;500;600&family=Inter:wght@400;500;600;700&display=swap" rel="stylesheet">
<style>
  :root {
    --bg-primary: #0a0c10;
    --bg-secondary: #12151c;
    --bg-card: rgba(20, 24, 34, 0.92);
    --bg-glass: rgba(26, 31, 44, 0.75);
    --border-color: rgba(255, 255, 255, 0.08);
    --border-hover: rgba(255, 255, 255, 0.18);
    --accent-blue: #0A84FF;
    --accent-cyan: #64D2FF;
    --accent-green: #30D158;
    --accent-orange: #FF9F0A;
    --accent-red: #FF453A;
    --text-primary: #F5F5F7;
    --text-secondary: #98989D;
    --text-tertiary: #636366;
    --radius-sm: 8px;
    --radius-md: 14px;
    --radius-lg: 20px;
    --radius-xl: 26px;
  }

  * { box-sizing: border-box; margin: 0; padding: 0; }

  body {
    font-family: -apple-system, BlinkMacSystemFont, 'SF Pro Display', 'Inter', system-ui, sans-serif;
    background: radial-gradient(circle at 50% 0%, #151a26 0%, #0a0c10 75%);
    color: var(--text-primary);
    min-height: 100vh;
    padding: 16px 22px 40px;
    display: flex;
    flex-direction: column;
    align-items: center;
  }

  /* Header */
  .app-header {
    width: 100%;
    max-width: 1520px;
    display: flex;
    justify-content: space-between;
    align-items: center;
    margin-bottom: 18px;
    padding: 12px 22px;
    background: var(--bg-glass);
    backdrop-filter: blur(24px) saturate(180%);
    -webkit-backdrop-filter: blur(24px) saturate(180%);
    border: 1px solid var(--border-color);
    border-radius: var(--radius-lg);
    box-shadow: 0 10px 30px rgba(0,0,0,0.35);
  }

  .brand-group { display: flex; align-items: center; gap: 12px; }

  .badge-icon {
    width: 38px; height: 38px;
    background: linear-gradient(135deg, #1e2838, #0d1017);
    border: 1px solid rgba(255, 255, 255, 0.15);
    border-radius: 10px;
    display: flex; align-items: center; justify-content: center;
    font-weight: 700; font-size: 16px; color: var(--accent-cyan);
    box-shadow: 0 4px 14px rgba(0,0,0,0.4), inset 0 1px 0 rgba(255,255,255,0.2);
  }

  .brand-title { font-size: 17px; font-weight: 600; letter-spacing: -0.3px; display: flex; align-items: center; gap: 8px; }
  .brand-subtitle { font-size: 12px; color: var(--text-secondary); font-weight: 400; }
  .header-actions { display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }

  .pill-badge {
    padding: 4px 10px; background: rgba(10, 132, 255, 0.12);
    color: var(--accent-cyan); border: 1px solid rgba(100, 210, 255, 0.25);
    border-radius: 20px; font-size: 12px; font-weight: 500;
  }

  /* 2-Column Classic Layout: Stage Left, Studio Right */
  .workspace-grid {
    width: 100%;
    max-width: 1520px;
    display: grid;
    grid-template-columns: minmax(480px, auto) 1fr;
    gap: 22px;
    align-items: start;
  }

  @media (max-width: 1120px) {
    .workspace-grid { grid-template-columns: 1fr; }
  }

  /* LEFT: Badge Hardware Stage */
  .hardware-stage-card {
    background: var(--bg-card);
    backdrop-filter: blur(24px);
    -webkit-backdrop-filter: blur(24px);
    border: 1px solid var(--border-color);
    border-radius: var(--radius-xl);
    padding: 20px;
    display: flex;
    flex-direction: column;
    align-items: center;
    box-shadow: 0 18px 45px rgba(0,0,0,0.45);
    position: sticky;
    top: 16px;
  }

  .stage-toolbar {
    width: 100%;
    display: flex;
    justify-content: space-between;
    align-items: center;
    margin-bottom: 12px;
    padding-bottom: 10px;
    border-bottom: 1px solid var(--border-color);
  }

  .stage-status-group { display: flex; align-items: center; gap: 8px; font-size: 12px; font-weight: 600; }
  .status-dot {
    width: 8px; height: 8px; border-radius: 50%;
    background: var(--accent-green); box-shadow: 0 0 8px var(--accent-green);
  }

  .stage-tools-group { display: flex; align-items: center; gap: 6px; }

  .zoom-pill {
    display: flex; align-items: center; gap: 4px;
    background: rgba(0, 0, 0, 0.35); padding: 3px 6px;
    border-radius: 8px; border: 1px solid var(--border-color);
  }

  .tool-btn {
    background: transparent; border: none; color: var(--text-secondary);
    width: 28px; height: 28px; border-radius: 6px; font-size: 13px;
    cursor: pointer; display: flex; align-items: center; justify-content: center;
    transition: all 0.15s ease;
  }
  .tool-btn:hover { background: var(--border-hover); color: var(--text-primary); }
  .tool-btn.active { background: rgba(10, 132, 255, 0.25); color: var(--accent-cyan); }
  .zoom-val { font-family: 'JetBrains Mono', monospace; font-size: 11px; min-width: 32px; text-align: center; color: var(--text-primary); }

  /* Hardware Badge Bezel Mockup */
  .badge-bezel-outer {
    background: linear-gradient(155deg, #242934, #12141a);
    padding: 16px 20px 18px 20px;
    border-radius: 24px;
    box-shadow: 0 20px 50px rgba(0,0,0,0.65), inset 0 1px 1px rgba(255,255,255,0.18), inset 0 -1px 2px rgba(0,0,0,0.6);
    border: 1px solid #333946;
    display: flex; flex-direction: column; align-items: center;
    width: fit-content;
    max-width: 100%;
    margin-bottom: 12px;
  }

  .badge-top-row {
    width: 100%; display: flex; justify-content: space-between; align-items: center; margin-bottom: 10px;
  }

  .badge-lanyard-slot {
    width: 48px; height: 5px; background: #0c0e12;
    border-radius: 3px; border: 1px solid #363c4a;
  }

  .badge-led {
    width: 7px; height: 7px; border-radius: 50%;
    background: #30D158; box-shadow: 0 0 6px #30D158;
  }

  /* Screen and Side UP/DOWN cluster */
  .badge-middle-cluster {
    display: flex;
    align-items: center;
    gap: 12px;
  }

  .epaper-viewport-box {
    background: #EAE6DF;
    border-radius: 6px;
    box-shadow: inset 0 0 10px rgba(0,0,0,0.2), 0 0 0 2px #0a0b0e, 0 0 0 3px #3d4352;
    position: relative;
    overflow: hidden;
    display: flex; align-items: center; justify-content: center;
  }

  .epaper-viewport-box.with-grain::after {
    content: ''; position: absolute; top: 0; left: 0; right: 0; bottom: 0;
    background-image: radial-gradient(rgba(0,0,0,0.035) 1px, transparent 0);
    background-size: 3px 3px; pointer-events: none; opacity: 0.8;
  }

  #epaperCanvas {
    display: block;
    image-rendering: pixelated;
    image-rendering: -moz-crisp-edges;
    image-rendering: crisp-edges;
  }

  #overlayCanvas {
    position: absolute; top: 0; left: 0; pointer-events: none;
  }

  /* Side Buttons (UP, DOWN) */
  .badge-side-buttons {
    display: flex;
    flex-direction: column;
    gap: 10px;
    justify-content: center;
  }

  .badge-side-buttons .hardware-btn {
    width: 58px;
    height: 52px;
  }

  /* Bottom Buttons (HOME, LEFT, RIGHT) */
  .badge-bottom-buttons {
    display: flex;
    justify-content: space-between;
    gap: 10px;
    margin-top: 14px;
    width: 100%;
  }

  .badge-bottom-buttons .hardware-btn {
    flex: 1;
    height: 42px;
  }

  .hardware-btn {
    background: linear-gradient(180deg, #373e4d, #20242e);
    border: 1px solid #485062; border-bottom: 3px solid #13161c;
    color: #e4e7ee; padding: 6px 10px; border-radius: 10px;
    font-size: 11px; font-weight: 700; letter-spacing: 0.5px;
    cursor: pointer; box-shadow: 0 3px 8px rgba(0,0,0,0.4), inset 0 1px 0 rgba(255,255,255,0.18);
    display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 1px;
    user-select: none; transition: transform 0.06s ease, background 0.1s ease;
    position: relative; overflow: hidden;
  }
  .hardware-btn .sub-key { font-size: 9px; color: var(--accent-cyan); font-family: 'JetBrains Mono', monospace; font-weight: 500; opacity: 0.85; }
  .hardware-btn:hover { background: linear-gradient(180deg, #41495a, #262b37); border-color: #5a6479; }
  .hardware-btn:active, .hardware-btn.active-press {
    transform: translateY(2px); border-bottom: 1px solid #13161c;
    box-shadow: 0 1px 3px rgba(0,0,0,0.6), inset 0 1px 2px rgba(0,0,0,0.4);
    background: linear-gradient(180deg, #20242e, #161820);
  }
  .hardware-btn.btn-home { background: linear-gradient(180deg, #3d4657, #242934); border-color: #546077; }

  .hold-progress-bar {
    position: absolute; bottom: 0; left: 0; right: 0; height: 3px;
    background: var(--accent-orange); transform: scaleX(0);
    transform-origin: left; transition: transform 0.5s linear; pointer-events: none;
  }

  .badge-bottom-meta {
    display: flex; justify-content: space-between; align-items: center;
    width: 100%; margin-top: 10px; font-size: 10px; font-weight: 600;
    letter-spacing: 0.8px; color: #586173; text-transform: uppercase;
  }

  /* Quick Actions Bar */
  .stage-actions-row {
    width: 100%; display: flex; gap: 6px; justify-content: center; flex-wrap: wrap; margin-top: 8px;
  }

  .btn {
    display: inline-flex; align-items: center; justify-content: center; gap: 6px;
    padding: 7px 12px; border-radius: 9px; font-size: 12px; font-weight: 600;
    cursor: pointer; border: none; transition: all 0.15s ease; user-select: none;
  }
  .btn:active { transform: scale(0.97); }
  .btn-primary { background: var(--accent-blue); color: white; box-shadow: 0 4px 12px rgba(10, 132, 255, 0.35); }
  .btn-primary:hover { background: #0077ed; }
  .btn-secondary { background: var(--bg-secondary); color: var(--text-primary); border: 1px solid var(--border-color); }
  .btn-secondary:hover { background: #1c212c; border-color: var(--border-hover); }
  .btn-secondary.active { background: rgba(10, 132, 255, 0.2); border-color: var(--accent-blue); color: var(--accent-cyan); }

  /* RIGHT: Studio Panels */
  .studio-card {
    background: var(--bg-card);
    backdrop-filter: blur(24px);
    -webkit-backdrop-filter: blur(24px);
    border: 1px solid var(--border-color);
    border-radius: var(--radius-xl);
    padding: 20px;
    box-shadow: 0 12px 35px rgba(0,0,0,0.35);
  }

  .studio-nav-bar {
    display: flex; gap: 6px; background: rgba(0,0,0,0.3);
    padding: 5px; border-radius: var(--radius-md);
    border: 1px solid var(--border-color); margin-bottom: 18px;
    overflow-x: auto;
  }

  .tab-btn {
    padding: 8px 14px; border-radius: 9px; font-size: 13px; font-weight: 600;
    color: var(--text-secondary); background: transparent; border: none;
    cursor: pointer; transition: all 0.15s ease; white-space: nowrap;
  }
  .tab-btn:hover { color: var(--text-primary); background: rgba(255,255,255,0.04); }
  .tab-btn.active { color: white; background: var(--accent-blue); box-shadow: 0 2px 8px rgba(10,132,255,0.4); }

  .panel-header {
    display: flex; justify-content: space-between; align-items: center; margin-bottom: 14px; padding-bottom: 10px;
    border-bottom: 1px solid var(--border-color);
  }
  .panel-title { font-size: 15px; font-weight: 600; letter-spacing: -0.2px; }
  .panel-badge { font-size: 11px; padding: 3px 8px; border-radius: 6px; background: rgba(255,255,255,0.08); color: var(--text-secondary); font-weight: 500; }

  /* Chips Grid */
  .chip-category-title { font-size: 11px; font-weight: 700; text-transform: uppercase; letter-spacing: 0.8px; color: var(--text-secondary); margin: 14px 0 6px 0; }
  .chip-category-title:first-child { margin-top: 0; }
  .screen-jump-grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(135px, 1fr)); gap: 8px; margin-bottom: 12px; }

  .jump-btn {
    background: var(--bg-secondary); border: 1px solid var(--border-color);
    color: var(--text-primary); padding: 8px 10px; border-radius: 9px;
    font-size: 12px; font-weight: 500; cursor: pointer; text-align: left;
    transition: all 0.12s ease; display: flex; align-items: center; justify-content: space-between;
  }
  .jump-btn:hover { background: #1c2230; border-color: var(--border-hover); transform: translateY(-1px); }
  .jump-btn.active { background: rgba(10, 132, 255, 0.2); border-color: var(--accent-blue); color: var(--accent-cyan); font-weight: 600; }
  .jump-btn .tag { font-size: 9px; padding: 2px 5px; border-radius: 4px; background: rgba(255,255,255,0.08); color: var(--text-secondary); }

  /* Form & Controls */
  .control-grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(220px, 1fr)); gap: 14px; }
  .form-group { display: flex; flex-direction: column; gap: 5px; }
  .form-group label {
    font-size: 12px; font-weight: 500; color: var(--text-secondary);
    display: flex; justify-content: space-between; align-items: center;
  }
  .form-group label .val { color: var(--accent-cyan); font-family: 'JetBrains Mono', monospace; font-size: 11px; }

  .input-text, .font-select {
    background: #11141b; border: 1px solid var(--border-color);
    color: var(--text-primary); padding: 8px 12px; border-radius: 8px;
    font-size: 13px; outline: none; transition: border-color 0.15s ease;
  }
  .input-text:focus, .font-select:focus { border-color: var(--accent-blue); }

  .input-range {
    -webkit-appearance: none; appearance: none; width: 100%; height: 6px;
    background: #1e2430; border-radius: 3px; outline: none; margin: 6px 0;
  }
  .input-range::-webkit-slider-thumb {
    -webkit-appearance: none; appearance: none; width: 16px; height: 16px;
    border-radius: 50%; background: var(--accent-blue); cursor: pointer;
    box-shadow: 0 2px 6px rgba(0,0,0,0.5);
  }

  /* Pixel Art Studio */
  .pixel-studio-layout { display: flex; gap: 16px; flex-wrap: wrap; align-items: flex-start; }
  .canvas-tool-col { display: flex; flex-direction: column; gap: 8px; min-width: 105px; }
  .pixel-canvas-wrapper {
    background: #11141b; border: 1px solid var(--border-color); border-radius: 12px;
    padding: 12px; display: flex; flex-direction: column; align-items: center; gap: 8px;
  }
  #paintCanvas { cursor: crosshair; image-rendering: pixelated; border-radius: 4px; border: 1px solid #333; }
  .preset-chips-row { display: flex; flex-wrap: wrap; gap: 6px; margin: 8px 0; }
  .preset-chip {
    padding: 4px 10px; background: var(--bg-secondary); border: 1px solid var(--border-color);
    border-radius: 8px; font-size: 11px; font-weight: 500; cursor: pointer; color: var(--text-primary);
  }
  .preset-chip:hover { background: #1d2330; }

  .code-viewer-box {
    background: #0c0e14; border: 1px solid var(--border-color); border-radius: 10px;
    padding: 12px; font-family: 'JetBrains Mono', monospace; font-size: 11px;
    color: #9cdcfe; max-height: 180px; overflow-y: auto; white-space: pre; line-height: 1.45;
  }

  .toast-container {
    position: fixed; bottom: 20px; right: 20px; z-index: 9999;
    display: flex; flex-direction: column; gap: 8px; pointer-events: none;
  }
  .toast {
    background: rgba(20, 24, 34, 0.95); backdrop-filter: blur(16px);
    border: 1px solid rgba(255,255,255,0.15); color: white;
    padding: 8px 16px; border-radius: 9px; font-size: 12px; font-weight: 500;
    box-shadow: 0 8px 24px rgba(0,0,0,0.5); opacity: 0; transform: translateY(8px);
    animation: toastIn 0.2s ease forwards;
  }
  @keyframes toastIn { to { opacity: 1; transform: translateY(0); } }
</style>
</head>
<body>

<div class="toast-container" id="toastContainer"></div>

<!-- Header -->
<header class="app-header">
  <div class="brand-group">
    <div class="badge-icon">ID</div>
    <div>
      <div class="brand-title">Onetap Labs Id <span style="font-size: 11px; color: var(--accent-cyan); font-weight: 600; background: rgba(10,132,255,0.15); padding: 2px 6px; border-radius: 6px;">v1.7.3</span></div>
      <div class="brand-subtitle">ESP32-S3 • 2.13" E-Paper Display Simulator & Studio</div>
    </div>
  </div>
  <div class="header-actions">
    <div class="pill-badge" id="screenBreadcrumb"><strong id="curScreenName">ID Card (Home)</strong></div>
    <button class="btn btn-secondary" id="btnMuteSound">🔊 Sound ON</button>
    <button class="btn btn-secondary" id="btnToggleGrain">📄 Grain</button>
    <button class="btn btn-primary" id="btnSnapshot">📸 Snapshot</button>
  </div>
</header>

<!-- Classic 2-Column Split Layout -->
<main class="workspace-grid">

  <!-- LEFT COLUMN: Badge Hardware Stage -->
  <section class="hardware-stage-card">
    <div class="stage-toolbar">
      <div class="stage-status-group">
        <div class="status-dot"></div>
        <span>250 × 122 E-PAPER</span>
      </div>
      <div class="stage-tools-group">
        <div class="zoom-pill">
          <button class="tool-btn" id="btnZoomOut" title="Zoom Out">-</button>
          <span class="zoom-val" id="valZoom">1.5x</span>
          <button class="tool-btn" id="btnZoomIn" title="Zoom In">+</button>
        </div>
        <button class="tool-btn" id="btnFlashWaveform" title="E-Ink Full Refresh Waveform Flash">⚡</button>
        <button class="tool-btn" id="btnToggleGhost" title="Ghosting Persistence">👻</button>
      </div>
    </div>

    <!-- Hardware Badge Frame Mockup -->
    <div class="badge-bezel-outer" id="hardwareBezel">
      <div class="badge-top-row">
        <div class="badge-lanyard-slot"></div>
        <div class="badge-led" id="badgeLed"></div>
      </div>

      <!-- Middle row: Screen + Side UP/DOWN buttons -->
      <div class="badge-middle-cluster">
        <!-- E-Paper Display Viewport -->
        <div class="epaper-viewport-box with-grain" id="viewportContainer">
          <canvas id="epaperCanvas" width="250" height="122"></canvas>
          <canvas id="overlayCanvas" width="250" height="122"></canvas>
        </div>

        <!-- Side Buttons (UP, DOWN) -->
        <div class="badge-side-buttons">
          <button class="hardware-btn" id="btnHwUp" title="UP / Prev (Up Arrow)">
            <span>▲ UP</span>
            <span class="sub-key">&uarr;</span>
          </button>
          <button class="hardware-btn" id="btnHwDown" title="DOWN / Next (Down Arrow)">
            <span>▼ DN</span>
            <span class="sub-key">&darr;</span>
          </button>
        </div>
      </div>

      <!-- Bottom row: HOME, LEFT, RIGHT buttons -->
      <div class="badge-bottom-buttons">
        <button class="hardware-btn btn-home" id="btnHwHome" title="HOME / Back (H / Esc)">
          <span>HOME</span>
          <span class="sub-key">H / Esc</span>
          <div class="hold-progress-bar" id="holdProgHome"></div>
        </button>
        <button class="hardware-btn" id="btnHwLeft" title="LEFT / Sync (Left Arrow)">
          <span>LEFT</span>
          <span class="sub-key">&larr;</span>
        </button>
        <button class="hardware-btn" id="btnHwRight" title="RIGHT / Select (Enter / Space)">
          <span>RIGHT</span>
          <span class="sub-key">&rarr; / Enter</span>
        </button>
      </div>

      <div class="badge-bottom-meta">
        <span>Onetap Labs Id</span>
        <span>GDEY0213B74 SPI</span>
      </div>
    </div>

    <!-- Stage Quick Action Bar -->
    <div class="stage-actions-row">
      <button class="btn btn-secondary" id="btnQuickHome">🏠 Home</button>
      <button class="btn btn-secondary" id="btnQuickMenu">📑 Menu</button>
      <button class="btn btn-secondary" id="btnQuickGames">🎮 Games</button>
      <button class="btn btn-secondary" id="btnQuickTools">🛠️ Tools</button>
      <button class="btn btn-secondary" id="btnCopyFramebuffer">📋 Copy Framebuffer</button>
    </div>
  </section>

  <!-- RIGHT COLUMN: Studio Tabs & Panels -->
  <section class="studio-card">
    <nav class="studio-nav-bar">
      <button class="tab-btn active" data-tab="tabScreens">🧭 Screens & Games (25+)</button>
      <button class="tab-btn" data-tab="tabPixelStudio">🎨 Monogram & Pixel Art</button>
      <button class="tab-btn" data-tab="tabCardIdentity">🪪 Identity & Geometry</button>
      <button class="tab-btn" data-tab="tabMusicJukebox">🎵 Music Jukebox (11 Tunes)</button>
    </nav>

    <!-- TAB 1: Screens Navigator -->
    <div class="tab-content" id="tabScreens">
      <div class="panel-header">
        <div class="panel-title">Badge Screen Navigator</div>
        <span class="panel-badge">Interactive • Full Firmware Coverage</span>
      </div>

      <div class="chip-category-title">🪪 Identity & Face Cards</div>
      <div class="screen-jump-grid">
        <button class="jump-btn active" data-goto="home"><span>ID Card (Home)</span> <span class="tag">0</span></button>
        <button class="jump-btn" data-goto="banner"><span>Badge Banner</span> <span class="tag">Face</span></button>
        <button class="jump-btn" data-goto="auth"><span>Auth Mark</span> <span class="tag">ECDSA</span></button>
        <button class="jump-btn" data-goto="qr"><span>QR VCard</span> <span class="tag">Scan</span></button>
        <button class="jump-btn" data-goto="gift"><span>Story Deck</span> <span class="tag">5 Cards</span></button>
      </div>

      <div class="chip-category-title">📑 Menus & Navigation</div>
      <div class="screen-jump-grid">
        <button class="jump-btn" data-goto="menu_root"><span>Main Menu</span> <span class="tag">Root</span></button>
        <button class="jump-btn" data-goto="menu_games"><span>Games Menu</span> <span class="tag">11 Games</span></button>
        <button class="jump-btn" data-goto="menu_tools"><span>Tools Menu</span> <span class="tag">6 Categories</span></button>
        <button class="jump-btn" data-goto="menu_card"><span>Card Submenu</span> <span class="tag">4 Tools</span></button>
        <button class="jump-btn" data-goto="menu_time"><span>Time Submenu</span> <span class="tag">4 Tools</span></button>
        <button class="jump-btn" data-goto="menu_net"><span>Network Menu</span> <span class="tag">4 Tools</span></button>
        <button class="jump-btn" data-goto="menu_sys"><span>System Menu</span> <span class="tag">4 Tools</span></button>
      </div>

      <div class="chip-category-title">🎮 Arcade & Logic Games (Playable!)</div>
      <div class="screen-jump-grid">
        <button class="jump-btn" data-goto="game_2048"><span>2048</span> <span class="tag">Puzzle</span></button>
        <button class="jump-btn" data-goto="game_snake"><span>Snake</span> <span class="tag">Arcade</span></button>
        <button class="jump-btn" data-goto="game_ttt"><span>Tic-Tac-Toe (AI)</span> <span class="tag">1P</span></button>
        <button class="jump-btn" data-goto="game_ttt2"><span>Tic-Tac-Toe (2P)</span> <span class="tag">2P</span></button>
        <button class="jump-btn" data-goto="game_life"><span>Game of Life</span> <span class="tag">Conway</span></button>
        <button class="jump-btn" data-goto="game_soko"><span>Sokoban</span> <span class="tag">Puzzle</span></button>
        <button class="jump-btn" data-goto="game_picross"><span>Picross</span> <span class="tag">Nonogram</span></button>
        <button class="jump-btn" data-goto="game_dungeon"><span>Dungeon RPG</span> <span class="tag">Rogue</span></button>
        <button class="jump-btn" data-goto="game_simon"><span>Simon</span> <span class="tag">Memory</span></button>
        <button class="jump-btn" data-goto="game_dice"><span>Dice Roll</span> <span class="tag">Random</span></button>
        <button class="jump-btn" data-goto="game_hilo"><span>Higher / Lower</span> <span class="tag">Streak</span></button>
      </div>

      <div class="chip-category-title">⏱️ Time & Audio Utilities</div>
      <div class="screen-jump-grid">
        <button class="jump-btn" data-goto="clock"><span>World Clock</span> <span class="tag">Analog</span></button>
        <button class="jump-btn" data-goto="stopwatch"><span>Stopwatch</span> <span class="tag">Precision</span></button>
        <button class="jump-btn" data-goto="timer"><span>Countdown Timer</span> <span class="tag">Alarm</span></button>
        <button class="jump-btn" data-goto="music"><span>Music Player</span> <span class="tag">11 Tunes</span></button>
      </div>

      <div class="chip-category-title">💼 Work Pipeline & Diagnostics</div>
      <div class="screen-jump-grid">
        <button class="jump-btn" data-goto="pipeline"><span>Pipeline Overview</span> <span class="tag">Projects</span></button>
        <button class="jump-btn" data-goto="project"><span>Project Tasks</span> <span class="tag">Drilldown</span></button>
        <button class="jump-btn" data-goto="task"><span>Task Details</span> <span class="tag">Wrap</span></button>
        <button class="jump-btn" data-goto="sysinfo"><span>System Telemetry</span> <span class="tag">ESP32</span></button>
        <button class="jump-btn" data-goto="hwinfo"><span>Hardware Specs</span> <span class="tag">SPI/I2C</span></button>
        <button class="jump-btn" data-goto="battadv"><span>Battery Graph</span> <span class="tag">24h Curve</span></button>
        <button class="jump-btn" data-goto="net"><span>WiFi Status</span> <span class="tag">RSSI</span></button>
        <button class="jump-btn" data-goto="setup"><span>WiFi Setup AP</span> <span class="tag">Captive</span></button>
        <button class="jump-btn" data-goto="pair"><span>Pair Badge</span> <span class="tag">PIN</span></button>
        <button class="jump-btn" data-goto="i2c"><span>I2C Scanner</span> <span class="tag">Bus</span></button>
        <button class="jump-btn" data-goto="fwup"><span>Firmware OTA</span> <span class="tag">Update</span></button>
        <button class="jump-btn" data-goto="settings"><span>Settings</span> <span class="tag">Config</span></button>
      </div>
    </div>

    <!-- TAB 2: Monogram & Pixel Art Studio -->
    <div class="tab-content" id="tabPixelStudio" style="display: none;">
      <div class="panel-header">
        <div class="panel-title">Custom Artwork & Monogram Studio</div>
        <span class="panel-badge">60×88 Live 1:1 Parity</span>
      </div>

      <div class="pixel-studio-layout">
        <div class="canvas-tool-col">
          <button class="btn btn-secondary active" id="toolPencil">✏️ Pencil</button>
          <button class="btn btn-secondary" id="toolEraser">🧹 Eraser</button>
          <button class="btn btn-secondary" id="btnInvertArt">🔄 Invert</button>
          <button class="btn btn-secondary" id="btnClearArt">🗑️ Clear</button>
          <button class="btn btn-secondary" id="btnUndoArt">↩️ Undo</button>
        </div>

        <div style="display: flex; flex-direction: column; gap: 12px; flex: 1; min-width: 280px;">
          <div class="pixel-canvas-wrapper">
            <canvas id="paintCanvas" width="120" height="176" style="width: 180px; height: 264px;"></canvas>
            <div style="display: flex; justify-content: space-between; width: 100%; font-size: 11px; color: var(--text-secondary); font-family: 'JetBrains Mono', monospace;">
              <span id="canvasCoord">X: 0, Y: 0</span>
              <span id="canvasModeLabel">Black Tile • White Ink</span>
            </div>
          </div>

          <div>
            <div class="form-group"><label><span>Quick Preset Artwork</span></label></div>
            <div class="preset-chips-row">
              <button class="preset-chip" data-preset="apple">🍎 Apple</button>
              <button class="preset-chip" data-preset="onetap">🔥 Onetap</button>
              <button class="preset-chip" data-preset="initials">🔤 Auto Initials</button>
              <button class="preset-chip" data-preset="skull">💀 Skull</button>
              <button class="preset-chip" data-preset="invader">👾 Invader</button>
              <button class="preset-chip" data-preset="chip">⚡ Chip</button>
              <button class="preset-chip" data-preset="heart">❤️ Heart</button>
              <button class="preset-chip" data-preset="qr">📱 QR</button>
            </div>
          </div>

          <div class="form-group" style="background: rgba(0,0,0,0.25); padding: 12px; border-radius: 10px; border: 1px solid var(--border-color);">
            <label><span>Import Image (PNG / JPG / Paste)</span></label>
            <div style="display: flex; gap: 10px; align-items: center; margin-top: 6px;">
              <input type="file" id="imageFileInput" accept="image/*" style="display: none;">
              <button class="btn btn-secondary" id="btnTriggerUpload">📁 Choose Image</button>
              <label style="font-size: 12px; display: flex; align-items: center; gap: 6px; cursor: pointer;">
                <input type="checkbox" id="checkDither" checked> Floyd-Steinberg Dither
              </label>
            </div>
            <div class="form-group" style="margin-top: 8px;">
              <label><span>Dither Threshold</span> <span class="val" id="valThreshold">128</span></label>
              <input type="range" class="input-range" id="inputThreshold" min="10" max="245" value="128">
            </div>
          </div>

          <div class="form-group">
            <div style="display: flex; justify-content: space-between; align-items: center;">
              <label><span>C++ Bitmap Code (Adafruit_GFX PROGMEM)</span></label>
              <button class="btn btn-secondary" id="btnCopyCppArt">📋 Copy Array</button>
            </div>
            <div class="code-viewer-box" id="cppArtViewer">// Generating C++ PROGMEM array...</div>
          </div>
        </div>
      </div>
    </div>

    <!-- TAB 3: Identity & Customizer -->
    <div class="tab-content" id="tabCardIdentity" style="display: none;">
      <div class="panel-header">
        <div class="panel-title">Badge Identity & Customizer</div>
        <span class="panel-badge">Zero-Overlap Layout</span>
      </div>

      <div class="control-grid">
        <div class="form-group">
          <label><span>Full Name</span></label>
          <input type="text" class="input-text" id="inputName" value="Melwin">
        </div>
        <div class="form-group">
          <label><span>Title / Role</span></label>
          <input type="text" class="input-text" id="inputTitle" value="Product CIA">
        </div>
        <div class="form-group">
          <label><span>Badge ID</span></label>
          <input type="text" class="input-text" id="inputId" value="ID-200">
        </div>
        <div class="form-group">
          <label><span>RTC Year</span></label>
          <input type="text" class="input-text" id="inputYear" value="2026">
        </div>
        <div class="form-group">
          <label><span>Brand Header Text</span></label>
          <input type="text" class="input-text" id="inputOrg" value="Onetap Labs">
        </div>
        <div class="form-group">
          <label><span>Battery Level</span> <span class="val" id="valBattery">88%</span></label>
          <input type="range" class="input-range" id="inputBattery" min="0" max="100" value="88">
          <label style="display: flex; align-items: center; gap: 6px; font-size: 11px; margin-top: 4px; cursor: pointer;">
            <input type="checkbox" id="checkCharging"> USB Power / Charging
          </label>
        </div>
      </div>

      <div class="panel-header" style="margin-top: 22px;">
        <div class="panel-title">Monogram Tile Dimensions</div>
      </div>

      <div class="control-grid">
        <div class="form-group">
          <label><span>Monogram Tile Width</span> <span class="val" id="valTileW">60 px</span></label>
          <input type="range" class="input-range" id="inputTileW" min="48" max="72" value="60">
        </div>
        <div class="form-group">
          <label><span>Monogram Tile Height</span> <span class="val" id="valTileH">88 px</span></label>
          <input type="range" class="input-range" id="inputTileH" min="70" max="88" value="88">
        </div>
        <div class="form-group">
          <label><span>Monogram Corner Radius</span> <span class="val" id="valTileR">6 px</span></label>
          <input type="range" class="input-range" id="inputTileR" min="0" max="12" value="6">
        </div>
        <div class="form-group">
          <label><span>Initials Font</span></label>
          <select class="font-select" id="selectFontMono">
            <option value="AUTO" selected>Auto-fit (F_BANNER)</option>
            <option value="F_BANNER">F_BANNER (20pt Bold)</option>
            <option value="F_NAME12">F_NAME12 (12pt Bold)</option>
            <option value="F_NAME11">F_NAME11 (11pt Bold)</option>
            <option value="F_NAME10">F_NAME10 (10pt Bold)</option>
            <option value="F_HEAD">F_HEAD (9pt SemiBold)</option>
            <option value="F_BODY">F_BODY (9pt Regular)</option>
            <option value="F_BOLD8">F_BOLD8 (8pt Bold)</option>
            <option value="F_MICRO5">F_MICRO5 (5×7 Micro)</option>
          </select>
        </div>
      </div>

      <div class="form-group" style="margin-top: 18px;">
        <div style="display: flex; justify-content: space-between; align-items: center;">
          <label><span>Generated Firmware `drawIdCard()` C++ Implementation</span></label>
          <button class="btn btn-secondary" id="btnCopyCppId">📋 Copy drawIdCard()</button>
        </div>
        <div class="code-viewer-box" id="cppIdViewer">// Generating drawIdCard() code...</div>
      </div>
    </div>

    <!-- TAB 4: Music Jukebox (11 Tunes) -->
    <div class="tab-content" id="tabMusicJukebox" style="display: none;">
      <div class="panel-header">
        <div class="panel-title">ESP32 Buzzer Jukebox (Web Audio API)</div>
        <span class="panel-badge">2730 Hz Resonant Transducer</span>
      </div>

      <div style="display: flex; flex-direction: column; gap: 14px;">
        <div style="display: flex; gap: 10px; align-items: center;">
          <button class="btn btn-primary" id="btnPlayTune">▶️ Play Selected Tune</button>
          <button class="btn btn-secondary" id="btnStopTune">⏹️ Stop</button>
          <span style="font-size: 12px; color: var(--text-secondary);" id="nowPlayingText">Select any tune below to hear its authentic buzzer melody</span>
        </div>

        <div class="chip-category-title">11 Public Domain Badge Tunes</div>
        <div class="screen-jump-grid" id="tunesListContainer">
          <!-- Populated dynamically -->
        </div>

        <div class="form-group" style="margin-top: 10px;">
          <label><span>Audio Volume</span> <span class="val" id="valVol">65%</span></label>
          <input type="range" class="input-range" id="inputVol" min="0" max="100" value="65">
        </div>
      </div>
    </div>
  </section>
</main>

<script>
"""

HTML_JS = r"""
// Embedded Adafruit_GFX Fonts
const FONTS = __FONT_DATA__;

// Display Dimensions
const W = 250, H = 122;

// Primary Framebuffers
const frameBuffer = new Uint8Array(W * H);
const ghostBuffer = new Uint8Array(W * H);
frameBuffer.fill(1);
ghostBuffer.fill(1);

// Monogram custom art (60x88 1-bit: 0=black, 1=white)
const ART_W = 60, ART_H = 88;
const customArt = new Uint8Array(ART_W * ART_H);
// Default tile is black, so initial art array is all black (0)
customArt.fill(0);
let useCustomArt = false;

// Core Simulation State
const state = {
  screen: 'home',
  name: 'Melwin',
  title: 'Product CIA',
  id: 'ID-200',
  year: '2026',
  org: 'Onetap Labs',
  battery: 88,
  charging: false,
  tileW: 60,
  tileH: 88,
  tileR: 6,
  cardR: 2,
  fontMono: 'AUTO',
  zoom: 1.5,
  ghostingEnabled: true,
  ghostIntensity: 0.15,
  showGrain: true,
  soundEnabled: true,
  volume: 0.65,
  
  // Menu navigation state
  menuId: 'root',
  menuViews: {
    root: { sel: 0, top: 0 },
    games: { sel: 0, top: 0 },
    tools: { sel: 0, top: 0 },
    card: { sel: 0, top: 0 },
    time: { sel: 0, top: 0 },
    net: { sel: 0, top: 0 },
    sys: { sel: 0, top: 0 },
    ttt: { sel: 0, top: 0 }
  },

  settingsSel: 0,
  settingsTop: 0,
  
  // Games states
  game2048: {
    grid: [0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0],
    score: 0,
    best: 2048,
    over: false
  },
  snake: {
    x: [10, 9, 8],
    y: [5, 5, 5],
    len: 3,
    dir: 1,
    fx: 16,
    fy: 5,
    score: 0,
    best: 140,
    dead: false,
    running: false
  },
  ttt: {
    grid: [0,0,0, 0,0,0, 0,0,0],
    cur: 4,
    winner: 0,
    mode: 'ai',
    turn: 1
  },
  life: {
    grid: Array.from({length: 18}, () => new Uint8Array(40)),
    gen: 0,
    running: false
  },
  soko: {
    lvl: 0,
    moves: 0,
    px: 2, py: 3,
    map: []
  },
  picross: {
    curX: 0, curY: 0,
    grid: Array.from({length: 8}, () => new Uint8Array(8))
  },
  dungeon: {
    px: 2, py: 2,
    hp: 20, maxHp: 20,
    gold: 0, lvl: 1,
    map: [
      "################",
      "#@..E....$....>#",
      "#..###..#####..#",
      "#..#.#..#...#..#",
      "#..#.#..#.#.#..#",
      "#..#.#..#.#.#..#",
      "#....P....#....#",
      "#..######.####.#",
      "################"
    ],
    msg: "Welcome to Dungeon!"
  },
  simon: {
    seq: [0, 1, 3, 2],
    pos: 0,
    score: 0,
    flashCur: -1
  },
  diceVal: 4,
  hilo: { cur: 42, score: 0, over: false },

  // Tools states
  musicSel: 0,
  stopwatch: { ms: 0, running: false, lastTick: 0 },
  timer: { sec: 300, maxSec: 300, running: false, lastTick: 0 },
  giftCard: 0,
  pipelineSel: 0,
  fwPct: 68
};

// ==========================================
// 1:1 ADAFRUIT_GFX GRAPHICS PRIMITIVES
// ==========================================

function clearDisplay(color = 1) {
  frameBuffer.fill(color ? 1 : 0);
}

function drawPixel(x, y, color = 0) {
  if (x < 0 || x >= W || y < 0 || y >= H) return;
  frameBuffer[y * W + x] = color ? 1 : 0;
}

function drawFastHLine(x, y, w, color = 0) {
  if (y < 0 || y >= H || w <= 0) return;
  let x0 = Math.max(0, x), x1 = Math.min(W - 1, x + w - 1);
  for (let i = x0; i <= x1; i++) frameBuffer[y * W + i] = color ? 1 : 0;
}

function drawFastVLine(x, y, h, color = 0) {
  if (x < 0 || x >= W || h <= 0) return;
  let y0 = Math.max(0, y), y1 = Math.min(H - 1, y + h - 1);
  for (let j = y0; j <= y1; j++) frameBuffer[j * W + x] = color ? 1 : 0;
}

function fillRect(x, y, w, h, color = 0) {
  if (w <= 0 || h <= 0) return;
  let x0 = Math.max(0, x), x1 = Math.min(W, x + w);
  let y0 = Math.max(0, y), y1 = Math.min(H, y + h);
  for (let j = y0; j < y1; j++) {
    let row = j * W;
    for (let i = x0; i < x1; i++) frameBuffer[row + i] = color ? 1 : 0;
  }
}

function drawRect(x, y, w, h, color = 0) {
  if (w <= 0 || h <= 0) return;
  drawFastHLine(x, y, w, color);
  drawFastHLine(x, y + h - 1, w, color);
  drawFastVLine(x, y, h, color);
  drawFastVLine(x + w - 1, y, h, color);
}

function drawCircleHelper(x0, y0, r, cornername, color = 0) {
  let f = 1 - r, ddF_x = 1, ddF_y = -2 * r, x = 0, y = r;
  while (x < y) {
    if (f >= 0) { y--; ddF_y += 2; f += ddF_y; }
    x++; ddF_x += 2; f += ddF_x;
    if (cornername & 0x4) { drawPixel(x0 + x, y0 + y, color); drawPixel(x0 + y, y0 + x, color); }
    if (cornername & 0x2) { drawPixel(x0 + x, y0 - y, color); drawPixel(x0 + y, y0 - x, color); }
    if (cornername & 0x8) { drawPixel(x0 - y, y0 + x, color); drawPixel(x0 - x, y0 + y, color); }
    if (cornername & 0x1) { drawPixel(x0 - x, y0 - y, color); drawPixel(x0 - y, y0 - x, color); }
  }
}

function fillCircleHelper(x0, y0, r, corners, delta, color = 0) {
  let f = 1 - r, ddF_x = 1, ddF_y = -2 * r, x = 0, y = r;
  while (x < y) {
    if (f >= 0) { y--; ddF_y += 2; f += ddF_y; }
    x++; ddF_x += 2; f += ddF_x;
    if (corners & 0x1) {
      drawFastVLine(x0 + x, y0 - y, 2 * y + 1 + delta, color);
      drawFastVLine(x0 + y, y0 - x, 2 * x + 1 + delta, color);
    }
    if (corners & 0x2) {
      drawFastVLine(x0 - x, y0 - y, 2 * y + 1 + delta, color);
      drawFastVLine(x0 - y, y0 - x, 2 * x + 1 + delta, color);
    }
  }
}

function drawRoundRect(x, y, w, h, r, color = 0) {
  if (w <= 0 || h <= 0) return;
  r = Math.min(r, Math.floor(w / 2), Math.floor(h / 2));
  if (r <= 0) { drawRect(x, y, w, h, color); return; }
  drawFastHLine(x + r, y, w - 2 * r, color);
  drawFastHLine(x + r, y + h - 1, w - 2 * r, color);
  drawFastVLine(x, y + r, h - 2 * r, color);
  drawFastVLine(x + w - 1, y + r, h - 2 * r, color);
  drawCircleHelper(x + r, y + r, r, 1, color);
  drawCircleHelper(x + w - r - 1, y + r, r, 2, color);
  drawCircleHelper(x + w - r - 1, y + h - r - 1, r, 4, color);
  drawCircleHelper(x + r, y + h - r - 1, r, 8, color);
}

function fillRoundRect(x, y, w, h, r, color = 0) {
  if (w <= 0 || h <= 0) return;
  r = Math.min(r, Math.floor(w / 2), Math.floor(h / 2));
  if (r <= 0) { fillRect(x, y, w, h, color); return; }
  fillRect(x + r, y, w - 2 * r, h, color);
  fillCircleHelper(x + w - r - 1, y + r, r, 1, h - 2 * r - 1, color);
  fillCircleHelper(x + r, y + r, r, 2, h - 2 * r - 1, color);
}

function drawCircle(x0, y0, r, color = 0) {
  let f = 1 - r, ddF_x = 1, ddF_y = -2 * r, x = 0, y = r;
  drawPixel(x0, y0 + r, color); drawPixel(x0, y0 - r, color);
  drawPixel(x0 + r, y0, color); drawPixel(x0 - r, y0, color);
  while (x < y) {
    if (f >= 0) { y--; ddF_y += 2; f += ddF_y; }
    x++; ddF_x += 2; f += ddF_x;
    drawPixel(x0 + x, y0 + y, color); drawPixel(x0 - x, y0 + y, color);
    drawPixel(x0 + x, y0 - y, color); drawPixel(x0 - x, y0 - y, color);
    drawPixel(x0 + y, y0 + x, color); drawPixel(x0 - y, y0 + x, color);
    drawPixel(x0 + y, y0 - x, color); drawPixel(x0 - y, y0 - x, color);
  }
}

function fillCircle(x0, y0, r, color = 0) {
  drawFastVLine(x0, y0 - r, 2 * r + 1, color);
  fillCircleHelper(x0, y0, r, 3, 0, color);
}

function drawLine(x0, y0, x1, y1, color = 0) {
  let dx = Math.abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  let dy = -Math.abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  let err = dx + dy;
  while (true) {
    drawPixel(x0, y0, color);
    if (x0 === x1 && y0 === y1) break;
    let e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

// ==========================================
// EXACT ADAFRUIT_GFX FONT RASTERIZER
// ==========================================

function drawChar(fontName, charCode, cursorX, cursorY, color = 0) {
  const font = FONTS[fontName];
  if (!font || charCode < font.first || charCode > font.last) return 0;
  const glyph = font.gl[charCode - font.first];
  if (!glyph) return 0;

  const bo = glyph.o;
  const w = glyph.w, h = glyph.h;
  const xo = glyph.x, yo = glyph.y;
  let bitOffset = bo * 8;

  for (let yy = 0; yy < h; yy++) {
    for (let xx = 0; xx < w; xx++) {
      const byteIdx = (bitOffset >> 3);
      const bitIdx = 7 - (bitOffset & 7);
      if ((font.bm[byteIdx] >> bitIdx) & 1) {
        drawPixel(cursorX + xo + xx, cursorY + yo + yy, color);
      }
      bitOffset++;
    }
  }
  return glyph.a;
}

function textW(str, fontName) {
  const font = FONTS[fontName];
  if (!font || !str) return 0;
  let w = 0;
  for (let i = 0; i < str.length; i++) {
    const c = str.charCodeAt(i);
    if (c >= font.first && c <= font.last) {
      w += font.gl[c - font.first].a;
    }
  }
  return w;
}

function textH(fontName) {
  const font = FONTS[fontName];
  return font ? font.yAdv : 10;
}

function textAt(str, fontName, x, y, color = 0) {
  if (!str) return;
  let cx = x;
  for (let i = 0; i < str.length; i++) {
    cx += drawChar(fontName, str.charCodeAt(i), cx, y, color);
  }
}

function drawCentered(str, fontName, y, color = 0) {
  const tw = textW(str, fontName);
  const x = Math.floor((W - tw) / 2);
  textAt(str, fontName, x, y, color);
}

function fitEllipsis(s, fontName, maxW) {
  if (textW(s, fontName) <= maxW) return s;
  const ell = "..";
  const ellW = textW(ell, fontName);
  let res = "";
  for (let i = 0; i < s.length; i++) {
    if (textW(res + s[i], fontName) + ellW > maxW) break;
    res += s[i];
  }
  return res + ell;
}

function textAtFit(str, fontName, x, y, maxW, color = 0) {
  const fitted = fitEllipsis(str, fontName, maxW);
  textAt(fitted, fontName, x, y, color);
}

function fitName(s, maxW) {
  const fonts = ['F_NAME12', 'F_NAME11', 'F_NAME10', 'F_HEAD', 'F_BODY', 'F_BOLD8', 'F_MICRO5'];
  for (const f of fonts) {
    if (textW(s, f) <= maxW) return f;
  }
  return 'F_MICRO5';
}

function drawWrapped(s, fontName, x, y, maxW, lineH, maxLines, color = 0) {
  if (!s) return;
  const words = s.split(' ');
  let line = '', lines = 0;
  for (let i = 0; i < words.length && lines < maxLines; i++) {
    const cand = line ? (line + ' ' + words[i]) : words[i];
    if (textW(cand, fontName) > maxW && line) {
      textAtFit(line, fontName, x, y + lines * lineH, maxW, color);
      lines++;
      line = words[i];
    } else {
      line = cand;
    }
  }
  if (line && lines < maxLines) {
    textAtFit(line, fontName, x, y + lines * lineH, maxW, color);
  }
}

// Layout helper
function drawHeader(title, hint) {
  fillRect(0, 0, W, 22, 0);
  textAt(title, 'F_HEAD', 8, 15, 1);
  if (hint) {
    const hw = textW(hint, 'F_BOLD8');
    textAt(hint, 'F_BOLD8', W - 8 - hw, 15, 1);
  }
}

function drawScrollbar(rows, n, top) {
  if (n <= rows) return;
  const tx = W - 7, ty = 26, th = 92;
  drawRect(tx, ty, 5, th, 0);
  let thumbH = Math.max(8, Math.floor(th * rows / n));
  let thumbY = ty + Math.floor((th - thumbH) * top / (n - rows));
  fillRect(tx + 1, thumbY + 1, 3, thumbH - 2, 0);
}

function drawPrompt(left, right, y = 112) {
  if (left) textAt(left, 'F_BOLD8', 8, y, 0);
  if (right) {
    const rw = textW(right, 'F_BOLD8');
    textAt(right, 'F_BOLD8', W - 8 - rw, y, 0);
  }
}

// ==========================================
// FIRMWARE MENUS DEFINITION
// ==========================================

const MENUS = {
  root: { title: "MENU", items: ["Pipeline", "Games", "Tools", "Settings"], parent: null },
  games: { title: "GAMES", items: ["2048", "Snake", "Tic-Tac-Toe", "Game of Life", "Sokoban", "Picross", "Dungeon", "Simon", "Dice Roll", "Higher / Lower", "< Back"], parent: 'root' },
  tools: { title: "TOOLS", items: ["Card", "Time", "Music", "Network", "System", "< Back"], parent: 'root' },
  card: { title: "CARD", items: ["ID Card", "Badge Banner", "Auth Mark", "QR Codes", "< Back"], parent: 'tools' },
  time: { title: "TIME", items: ["World Clock", "Stopwatch", "Countdown Timer", "Music", "< Back"], parent: 'tools' },
  net: { title: "NETWORK", items: ["WiFi Status", "WiFi Setup AP", "Pair Badge", "Check for Update", "< Back"], parent: 'tools' },
  sys: { title: "SYSTEM", items: ["Power / Build Info", "Hardware Specs", "Battery Detail", "I2C Bus Scan", "< Back"], parent: 'tools' },
  ttt: { title: "TIC-TAC-TOE", items: ["vs Smart AI", "2-Player Badge", "< Back"], parent: 'games' }
};

const SETTINGS_ITEMS = [
  { label: 'Buzzer Sound', val: 'ON', options: ['ON', 'OFF'] },
  { label: 'Auto Sleep', val: '15m', options: ['5m', '15m', '1h', 'Never'] },
  { label: 'Clock Format', val: '24h', options: ['24h', '12h'] },
  { label: 'Invert Screen', val: 'NO', options: ['NO', 'YES'] },
  { label: 'Refresh Mode', val: 'Partial', options: ['Partial', 'Full Clean'] },
  { label: 'LED Status', val: 'ON', options: ['ON', 'OFF'] }
];

// ==========================================
// 11 AUTHENTIC BUZZER TUNES (FROM FIRMWARE)
// ==========================================

const MUSIC_TUNES = [
  {
    name: "Onetap",
    notes: [
      { hz: 1568, ms: 90 }, { hz: 2093, ms: 90 }, { hz: 2637, ms: 90 }, { hz: 3136, ms: 260 },
      { hz: 0, ms: 70 }, { hz: 2637, ms: 90 }, { hz: 3136, ms: 340 }
    ]
  },
  {
    name: "Ode to Joy",
    notes: [
      { hz: 2637, ms: 220 }, { hz: 2637, ms: 220 }, { hz: 2794, ms: 220 }, { hz: 3136, ms: 220 },
      { hz: 3136, ms: 220 }, { hz: 2794, ms: 220 }, { hz: 2637, ms: 220 }, { hz: 2349, ms: 220 },
      { hz: 2093, ms: 220 }, { hz: 2093, ms: 220 }, { hz: 2349, ms: 220 }, { hz: 2637, ms: 220 },
      { hz: 2637, ms: 330 }, { hz: 2349, ms: 110 }, { hz: 2349, ms: 440 }
    ]
  },
  {
    name: "Fur Elise",
    notes: [
      { hz: 2637, ms: 150 }, { hz: 2489, ms: 150 }, { hz: 2637, ms: 150 }, { hz: 2489, ms: 150 }, { hz: 2637, ms: 150 },
      { hz: 1976, ms: 150 }, { hz: 2349, ms: 150 }, { hz: 2093, ms: 150 }, { hz: 1760, ms: 380 },
      { hz: 0, ms: 120 },
      { hz: 2637, ms: 150 }, { hz: 2489, ms: 150 }, { hz: 2637, ms: 150 }, { hz: 2489, ms: 150 }, { hz: 2637, ms: 150 },
      { hz: 1976, ms: 150 }, { hz: 2349, ms: 150 }, { hz: 2093, ms: 150 }, { hz: 1760, ms: 480 }
    ]
  },
  {
    name: "Minuet in G",
    notes: [
      { hz: 2349, ms: 300 }, { hz: 1568, ms: 110 }, { hz: 1760, ms: 110 }, { hz: 1976, ms: 110 }, { hz: 2093, ms: 110 },
      { hz: 2349, ms: 300 }, { hz: 1568, ms: 300 }, { hz: 1568, ms: 300 },
      { hz: 2637, ms: 300 }, { hz: 2093, ms: 110 }, { hz: 2349, ms: 110 }, { hz: 2637, ms: 110 }, { hz: 2960, ms: 110 },
      { hz: 3136, ms: 300 }, { hz: 1568, ms: 300 }, { hz: 1568, ms: 300 }
    ]
  },
  {
    name: "Greensleeves",
    notes: [
      { hz: 1760, ms: 200 }, { hz: 2093, ms: 300 }, { hz: 2349, ms: 150 }, { hz: 2637, ms: 300 }, { hz: 2794, ms: 150 },
      { hz: 2637, ms: 300 }, { hz: 2349, ms: 150 }, { hz: 1976, ms: 300 }, { hz: 1568, ms: 150 },
      { hz: 1760, ms: 300 }, { hz: 1976, ms: 150 }, { hz: 2093, ms: 300 }, { hz: 1760, ms: 150 },
      { hz: 1760, ms: 300 }, { hz: 1661, ms: 150 }, { hz: 1760, ms: 450 }
    ]
  },
  {
    name: "Charge!",
    notes: [
      { hz: 1568, ms: 120 }, { hz: 2093, ms: 120 }, { hz: 2637, ms: 120 }, { hz: 3136, ms: 240 },
      { hz: 0, ms: 60 }, { hz: 2637, ms: 120 }, { hz: 3136, ms: 420 }
    ]
  },
  {
    name: "Korobeiniki",
    notes: [
      { hz: 2637, ms: 416 }, { hz: 1976, ms: 208 }, { hz: 2093, ms: 208 }, { hz: 2349, ms: 416 }, { hz: 2093, ms: 208 }, { hz: 1976, ms: 208 },
      { hz: 1760, ms: 416 }, { hz: 1760, ms: 208 }, { hz: 2093, ms: 208 }, { hz: 2637, ms: 416 }, { hz: 2349, ms: 208 }, { hz: 2093, ms: 208 },
      { hz: 1976, ms: 624 }, { hz: 2093, ms: 208 }, { hz: 2349, ms: 416 }, { hz: 2637, ms: 416 }, { hz: 2093, ms: 416 }, { hz: 1760, ms: 416 },
      { hz: 1760, ms: 416 }
    ]
  },
  {
    name: "Fifth",
    notes: [
      { hz: 3136, ms: 140 }, { hz: 3136, ms: 140 }, { hz: 3136, ms: 140 }, { hz: 2489, ms: 700 },
      { hz: 0, ms: 150 },
      { hz: 2794, ms: 140 }, { hz: 2794, ms: 140 }, { hz: 2794, ms: 140 }, { hz: 2349, ms: 900 }
    ]
  },
  {
    name: "The Lick",
    notes: [
      { hz: 2349, ms: 277 }, { hz: 2637, ms: 277 }, { hz: 2794, ms: 277 }, { hz: 3136, ms: 277 },
      { hz: 2637, ms: 555 }, { hz: 2093, ms: 277 }, { hz: 2349, ms: 900 }
    ]
  },
  {
    name: "Merry Xmas",
    notes: [
      { hz: 2093, ms: 428 }, { hz: 2794, ms: 428 }, { hz: 2794, ms: 214 }, { hz: 3136, ms: 214 }, { hz: 2794, ms: 214 }, { hz: 2637, ms: 214 },
      { hz: 2349, ms: 428 }, { hz: 2349, ms: 428 }, { hz: 2349, ms: 428 }, { hz: 3136, ms: 428 }, { hz: 3136, ms: 214 }, { hz: 3520, ms: 214 },
      { hz: 3136, ms: 214 }, { hz: 2794, ms: 214 }, { hz: 2637, ms: 428 }, { hz: 2093, ms: 428 }, { hz: 2093, ms: 428 }, { hz: 3520, ms: 428 },
      { hz: 3520, ms: 214 }, { hz: 3729, ms: 214 }, { hz: 3520, ms: 214 }, { hz: 3136, ms: 214 }, { hz: 2794, ms: 428 }, { hz: 2349, ms: 428 }
    ]
  },
  {
    name: "Happy Bday",
    notes: [
      { hz: 2093, ms: 342 }, { hz: 2093, ms: 171 }, { hz: 2349, ms: 513 }, { hz: 2093, ms: 513 }, { hz: 2794, ms: 513 }, { hz: 2637, ms: 1028 },
      { hz: 2093, ms: 342 }, { hz: 2093, ms: 171 }, { hz: 2349, ms: 513 }, { hz: 2093, ms: 513 }, { hz: 3136, ms: 513 }, { hz: 2794, ms: 1028 },
      { hz: 2093, ms: 342 }, { hz: 2093, ms: 171 }, { hz: 4186, ms: 513 }, { hz: 3520, ms: 513 }, { hz: 2794, ms: 513 }, { hz: 2637, ms: 513 },
      { hz: 2349, ms: 513 }, { hz: 3729, ms: 342 }, { hz: 3729, ms: 171 }, { hz: 3520, ms: 513 }, { hz: 2794, ms: 513 }, { hz: 3136, ms: 513 },
      { hz: 2794, ms: 1028 }
    ]
  }
];

// ==========================================
// ALL 25+ SCREEN RENDER FUNCTIONS
// ==========================================

function renderIdCard() {
  clearDisplay(1);
  drawRoundRect(0, 0, W, H, state.cardR, 0);

  // Header bar: solid black with brand and battery
  fillRoundRect(1, 1, W - 2, 22, 2, 0);
  textAt(state.org, 'F_HEAD', 10, 16, 1);

  // Micro battery capsule
  const battW = 22, battH = 10;
  const battX = W - 10 - battW - 2, battY = 6;
  drawRoundRect(battX, battY, battW, battH, 2, 1);
  fillRect(battX + battW, battY + 3, 2, 4, 1); // terminal nub

  if (state.charging) {
    fillRect(battX + 2, battY + 2, battW - 4, battH - 4, 1);
    const cx = battX + Math.floor(battW / 2);
    drawLine(cx + 2, battY + 1, cx - 2, battY + 5, 0);
    drawLine(cx - 2, battY + 5, cx + 1, battY + 4, 0);
    drawLine(cx + 1, battY + 4, cx - 2, battY + battH - 1, 0);
  } else {
    const innerW = Math.max(0, Math.floor((battW - 4) * (Math.min(100, Math.max(0, state.battery)) / 100)));
    if (innerW > 0) fillRect(battX + 2, battY + 2, innerW, battH - 4, 1);
    const battStr = state.battery + '%';
    const bw = textW(battStr, 'F_BOLD8');
    textAt(battStr, 'F_BOLD8', battX - bw - 6, 16, 1);
  }

  // Monogram Tile (60x88)
  const bx = 7, by = 28, bwTile = state.tileW, bhTile = state.tileH;
  fillRoundRect(bx, by, bwTile, bhTile, state.tileR, 0);
  drawRoundRect(bx + 2, by + 2, bwTile - 4, bhTile - 4, Math.max(0, state.tileR - 2), 1);

  if (useCustomArt) {
    // Exact 1:1 parity with draw pad: 0=black, 1=white
    for (let py = 0; py < Math.min(bhTile, ART_H); py++) {
      for (let px = 0; px < Math.min(bwTile, ART_W); px++) {
        const val = customArt[py * ART_W + px];
        drawPixel(bx + px, by + py, val);
      }
    }
  } else {
    const words = state.name.trim().split(/\\s+/);
    let ini = (words.length > 1 ? (words[0][0] + words[1][0]) : words[0].slice(0, 2)).toUpperCase();
    const monoFont = state.fontMono === 'AUTO' ? 'F_BANNER' : state.fontMono;
    const tw = textW(ini, monoFont);
    const mx = bx + Math.floor((bwTile - tw) / 2);
    const my = by + Math.floor(bhTile / 2) + 9;
    textAt(ini, monoFont, mx, my, 1);
  }

  // Identity Column (Right)
  const x0 = bx + bwTile + 12;
  const idW = W - x0 - 8;

  // Name — largest font that fits
  const nameFont = fitName(state.name, idW);
  textAtFit(state.name, nameFont, x0, 52, idW, 0);

  // Title / Role (wrapped)
  const twoLine = textW(state.title, 'F_BODY') > idW;
  drawWrapped(state.title, 'F_BODY', x0, twoLine ? 66 : 72, idW, 13, 2, 0);

  // Hairline section divider
  drawFastHLine(x0, 88, idW, 0);

  // Bottom metadata shelf: Badge ID on left, Year on right
  const yrStr = state.year ? String(state.year) : "";
  let idMax = idW;
  if (yrStr) {
    const yw = textW(yrStr, 'F_BOLD8');
    textAt(yrStr, 'F_BOLD8', x0 + idW - yw, 108, 0);
    idMax = Math.max(16, idW - yw - 8);
  }
  textAtFit(state.id, 'F_BODY', x0, 108, idMax, 0);
}

function renderBanner() {
  clearDisplay(1);
  drawRoundRect(0, 0, W, H, 4, 0);
  drawCentered("Onetap", 'F_BANNER', 58, 0);
  drawCentered("LABS", 'F_BANNER', 100, 0);
}

function renderAuth() {
  clearDisplay(1);
  drawRoundRect(0, 0, W, H, 4, 0);
  fillRoundRect(2, 2, W - 4, 20, 3, 0);
  fillCircle(9, 12, 2, 1);
  textAt(state.org, 'F_HEAD', 15, 16, 1);
  drawCentered("INTERNAL AUTH", 'F_NAME11', 62, 0);
  drawCentered("VERIFIED ACCESS", 'F_BODY', 94, 0);
}

function renderQr() {
  clearDisplay(1);
  drawHeader('QR CODE', '< > page');
  const qx = 14, qy = 26, qs = 88;
  drawRect(qx, qy, qs, qs, 0);
  for (let r = 0; r < 9; r++) {
    for (let c = 0; c < 9; c++) {
      if ((r + c * 3) % 2 === 0) fillRect(qx + 4 + c * 9, qy + 4 + r * 9, 6, 6, 0);
    }
  }
  const tx = qx + qs + 10, txW = W - tx - 4;
  textAtFit(state.name, 'F_BOLD8', tx, 50, txW, 0);
  const urlStr = 'onetap.id/' + state.name.split(' ')[0].toLowerCase();
  textAtFit(urlStr, 'F_BODY', tx, 66, txW, 0);
  textAt('Scan to', 'F_BOLD8', tx, 88, 0);
  textAt('connect', 'F_BOLD8', tx, 100, 0);
}

function renderGift() {
  clearDisplay(1);
  const cards = [
    { head: "WHY WE MADE IT", sub: "Handcrafted hardware", body: "A tribute to physical badges and tactile interaction." },
    { head: "ONETAP LABS", sub: "Systems & Devices", body: "Designing connected badges that blend physical craft with code." },
    { head: "OUR TEAM", sub: "Creators & Engineers", body: "Austin (Founder) • Melwin (Product) • Brian (Hardware)" },
    { head: "BADGE TECH", sub: "ESP32-S3 + E-Paper", body: "2.13-inch SPI E-Paper, 5 tactile keys, Qwiic I2C, LiPo charger." },
    { head: "CONNECT", sub: "onetaplabs.com", body: "Hold LEFT anytime from Home to sync tasks and identity." }
  ];
  const c = cards[state.giftCard % cards.length];
  drawHeader(c.head, (state.giftCard + 1) + '/5');
  textAt(c.sub, 'F_BOLD8', 10, 44, 0);
  drawWrapped(c.body, 'F_BODY', 10, 68, W - 20, 16, 3, 0);
  drawPrompt("< > flip card", "HOME = exit");
}

function renderMenuScreen() {
  clearDisplay(1);
  const m = MENUS[state.menuId] || MENUS.root;
  const v = state.menuViews[state.menuId] || { sel: 0, top: 0 };
  drawHeader(m.title, "=open");

  const LIST_ROWS = 5, LIST_Y0 = 40, LIST_DY = 19;
  for (let r = 0; r < LIST_ROWS; r++) {
    const idx = v.top + r;
    if (idx >= m.items.length) break;
    const y = LIST_Y0 + r * LIST_DY;
    const isSel = (idx === v.sel);
    if (isSel) {
      fillRect(0, y - 13, W - 8, LIST_DY - 1, 0);
      textAt(m.items[idx], 'F_HEAD', 10, y, 1);
    } else {
      textAt(m.items[idx], 'F_HEAD', 10, y, 0);
    }
  }
  drawScrollbar(LIST_ROWS, m.items.length, v.top);
}

function renderSettingsScreen() {
  clearDisplay(1);
  drawHeader("SETTINGS", "< > change");
  const LIST_ROWS = 5, LIST_Y0 = 40, LIST_DY = 19;
  for (let r = 0; r < LIST_ROWS; r++) {
    const idx = state.settingsTop + r;
    if (idx >= SETTINGS_ITEMS.length) break;
    const y = LIST_Y0 + r * LIST_DY;
    const isSel = (idx === state.settingsSel);
    const item = SETTINGS_ITEMS[idx];
    const valW = textW(item.val, 'F_BOLD8');
    if (isSel) {
      fillRect(0, y - 13, W - 8, LIST_DY - 1, 0);
      textAt(item.label, 'F_HEAD', 10, y, 1);
      textAt(item.val, 'F_BOLD8', W - 16 - valW, y, 1);
    } else {
      textAt(item.label, 'F_HEAD', 10, y, 0);
      textAt(item.val, 'F_BOLD8', W - 16 - valW, y, 0);
    }
  }
  drawScrollbar(LIST_ROWS, SETTINGS_ITEMS.length, state.settingsTop);
}

function render2048() {
  clearDisplay(1);
  const cs = 28, bx = 4, by = 6;
  const g = state.game2048.grid;
  for (let r = 0; r < 4; ++r) {
    for (let c = 0; c < 4; ++c) {
      const x = bx + c * cs, y = by + r * cs;
      drawRect(x, y, cs, cs, 0);
      const v = g[r * 4 + c];
      if (!v) continue;
      const t = String(v);
      if (v >= 128) {
        fillRect(x + 1, y + 1, cs - 2, cs - 2, 0);
        const tw = textW(t, 'F_BOLD8');
        textAt(t, 'F_BOLD8', x + Math.floor((cs - tw) / 2), y + Math.floor(cs / 2) + 5, 1);
      } else {
        const f = (v >= 16) ? 'F_BOLD8' : 'F_BODY';
        const tw = textW(t, f);
        textAt(t, f, x + Math.floor((cs - tw) / 2), y + Math.floor(cs / 2) + 5, 0);
      }
    }
  }
  const px = bx + 4 * cs + 10;
  textAt("2048", 'F_NAME12', px, 30, 0);
  textAt(String(state.game2048.score), 'F_BODY', px, 56, 0);
  textAt("best " + state.game2048.best, 'F_BOLD8', px, 76, 0);
  if (state.game2048.over) {
    textAt("GAME OVER", 'F_BOLD8', px, 100, 0);
    textAt("RIGHT=new", 'F_BOLD8', px, 116, 0);
  } else {
    textAt("arrows=slide", 'F_BOLD8', px, 116, 0);
  }
}

// 2048 Game Engine
function g2048Spawn() {
  const free = [];
  for (let i = 0; i < 16; i++) {
    if (!state.game2048.grid[i]) free.push(i);
  }
  if (free.length === 0) return;
  const pick = free[Math.floor(Math.random() * free.length)];
  state.game2048.grid[pick] = (Math.random() < 0.1) ? 4 : 2;
}

function g2048Reset() {
  state.game2048.grid.fill(0);
  state.game2048.score = 0;
  state.game2048.over = false;
  g2048Spawn();
  g2048Spawn();
}

function g2048Line(v) {
  const t = [0, 0, 0, 0];
  let k = 0;
  let changed = false;
  for (let i = 0; i < 4; ++i) {
    if (v[i]) t[k++] = v[i];
  }
  for (let i = 0; i < 3; ++i) {
    if (t[i] && t[i] === t[i + 1]) {
      t[i] = t[i] * 2;
      state.game2048.score += t[i];
      for (let j = i + 1; j < 3; ++j) t[j] = t[j + 1];
      t[3] = 0;
    }
  }
  for (let i = 0; i < 4; ++i) {
    if (v[i] !== t[i]) changed = true;
    v[i] = t[i];
  }
  return changed;
}

function g2048Move(dir) { // 0=left 1=right 2=up 3=down
  let moved = false;
  const g = state.game2048.grid;
  for (let a = 0; a < 4; ++a) {
    const line = [0, 0, 0, 0];
    for (let b = 0; b < 4; ++b) {
      const idx = (dir < 2) ? a * 4 + (dir === 0 ? b : 3 - b)
                            : (dir === 2 ? b : 3 - b) * 4 + a;
      line[b] = g[idx];
    }
    if (g2048Line(line)) moved = true;
    for (let b = 0; b < 4; ++b) {
      const idx = (dir < 2) ? a * 4 + (dir === 0 ? b : 3 - b)
                            : (dir === 2 ? b : 3 - b) * 4 + a;
      g[idx] = line[b];
    }
  }
  return moved;
}

function g2048CanMove() {
  const g = state.game2048.grid;
  for (let i = 0; i < 16; ++i) if (!g[i]) return true;
  for (let r = 0; r < 4; ++r) {
    for (let c = 0; c < 4; ++c) {
      const v = g[r * 4 + c];
      if (c < 3 && v === g[r * 4 + c + 1]) return true;
      if (r < 3 && v === g[(r + 1) * 4 + c]) return true;
    }
  }
  return false;
}

function g2048Do(dir) {
  if (state.game2048.over) return false;
  if (!g2048Move(dir)) return false;
  g2048Spawn();
  if (state.game2048.score > state.game2048.best) {
    state.game2048.best = state.game2048.score;
  }
  if (!g2048CanMove()) state.game2048.over = true;
  return true;
}

function renderSnake() {
  clearDisplay(1);
  const s = state.snake;
  const cell = 8, ox = 4, oy = 24;
  const gw = 22, gh = 11;
  drawRect(ox - 2, oy - 2, gw * cell + 4, gh * cell + 4, 0);

  for (let i = 0; i < s.len; i++) {
    const x = ox + s.x[i] * cell, y = oy + s.y[i] * cell;
    if (i === 0) fillRect(x, y, cell, cell, 0);
    else fillRect(x + 1, y + 1, cell - 2, cell - 2, 0);
  }
  fillCircle(ox + s.fx * cell + 4, oy + s.fy * cell + 4, 3, 0);

  const px = ox + gw * cell + 8;
  textAt("SNAKE", 'F_HEAD', px, 38, 0);
  textAt(String(s.score), 'F_NAME12', px, 62, 0);
  textAt("best " + s.best, 'F_BOLD8', px, 82, 0);
  if (s.dead) {
    textAt("DEAD!", 'F_BOLD8', px, 98, 0);
    textAt("RT=retry", 'F_BOLD8', px, 114, 0);
  } else {
    textAt("Arrows", 'F_BOLD8', px, 114, 0);
  }
}

function renderTTT() {
  clearDisplay(1);
  const t = state.ttt;
  drawHeader("TIC-TAC-TOE", t.mode === 'ai' ? "vs Smart AI" : "2-Player");
  const ox = 18, oy = 26, cs = 28;
  drawLine(ox + cs, oy, ox + cs, oy + cs * 3, 0);
  drawLine(ox + cs * 2, oy, ox + cs * 2, oy + cs * 3, 0);
  drawLine(ox, oy + cs, ox + cs * 3, oy + cs, 0);
  drawLine(ox, oy + cs * 2, ox + cs * 3, oy + cs * 2, 0);

  for (let i = 0; i < 9; i++) {
    const r = Math.floor(i / 3), c = i % 3;
    const cx = ox + c * cs, cy = oy + r * cs;
    if (i === t.cur && t.winner === 0) {
      drawRect(cx + 2, cy + 2, cs - 4, cs - 4, 0);
    }
    const val = t.grid[i];
    if (val === 1) {
      drawLine(cx + 6, cy + 6, cx + cs - 6, cy + cs - 6, 0);
      drawLine(cx + cs - 6, cy + 6, cx + 6, cy + cs - 6, 0);
    } else if (val === 2) {
      drawCircle(cx + cs / 2, cy + cs / 2, cs / 2 - 5, 0);
    }
  }

  const tx = ox + cs * 3 + 12;
  if (t.winner === 1) textAt("X WINS!", 'F_NAME10', tx, 52, 0);
  else if (t.winner === 2) textAt("O WINS!", 'F_NAME10', tx, 52, 0);
  else if (t.winner === 3) textAt("DRAW MATCH", 'F_BOLD8', tx, 52, 0);
  else textAt((t.turn === 1 ? "X Turn" : "O Turn"), 'F_BOLD8', tx, 52, 0);

  textAt("Arrows = move", 'F_BODY', tx, 74, 0);
  textAt("RIGHT = place", 'F_BOLD8', tx, 94, 0);
  textAt("HOME = back", 'F_BOLD8', tx, 114, 0);
}

function renderLife() {
  clearDisplay(1);
  const cell = 6, ox = 2, oy = 2;
  for (let y = 0; y < 18; y++) {
    for (let x = 0; x < 40; x++) {
      if (state.life.grid[y][x]) {
        fillRect(ox + x * cell, oy + y * cell, cell - 1, cell - 1, 0);
      }
    }
  }
  fillRect(0, H - 16, W, 16, 0);
  const info = "G:" + state.life.gen + " (Life)";
  textAt(info, 'F_BOLD8', 6, H - 4, 1);
  textAt("RT:step  DN:run  HM:menu", 'F_BOLD8', W - 142, H - 4, 1);
}

function renderSokoban() {
  clearDisplay(1);
  drawHeader("SOKOBAN", "Lvl " + (state.soko.lvl + 1));
  const ox = 14, oy = 26, cs = 11;
  const levelMaps = [
    ["  ##### ","  #@$.# ","  ##### "],
    ["  ##### ","  #@O#  ","  #.##  ","  ###   "],
    [" #####  "," #@ $ # "," # .#.# "," #####  "]
  ];
  const curMap = levelMaps[state.soko.lvl % levelMaps.length];
  for (let r = 0; r < curMap.length; r++) {
    for (let c = 0; c < curMap[r].length; c++) {
      const ch = curMap[r][c];
      const cx = ox + c * cs, cy = oy + r * cs;
      if (ch === '#') fillRect(cx, cy, cs - 1, cs - 1, 0);
      else if (ch === '$') drawRect(cx + 1, cy + 1, cs - 3, cs - 3, 0);
      else if (ch === '.') fillCircle(cx + cs / 2, cy + cs / 2, 2, 0);
      else if (ch === '@') {
        fillCircle(cx + cs / 2, cy + cs / 2, 3, 0);
        drawCircle(cx + cs / 2, cy + cs / 2, 4, 0);
      }
    }
  }
  const tx = ox + 8 * cs + 14;
  textAt("Push $ to .", 'F_BOLD8', tx, 46, 0);
  textAt("Moves: " + state.soko.moves, 'F_BODY', tx, 68, 0);
  textAt("Arrows = Walk", 'F_BOLD8', tx, 90, 0);
  textAt("HOME = Menu", 'F_BOLD8', tx, 110, 0);
}

function renderPicross() {
  clearDisplay(1);
  drawHeader("PICROSS", "8x8 Grid");
  const ox = 30, oy = 30, cs = 10;
  for (let r = 0; r < 8; r++) {
    for (let c = 0; c < 8; c++) {
      const cx = ox + c * cs, cy = oy + r * cs;
      drawRect(cx, cy, cs, cs, 0);
      if (state.picross.grid[r][c] === 1) fillRect(cx + 1, cy + 1, cs - 2, cs - 2, 0);
      if (r === state.picross.curY && c === state.picross.curX) drawRect(cx + 2, cy + 2, cs - 4, cs - 4, 0);
    }
  }
  const tx = ox + 8 * cs + 16;
  textAt("Clues: 6, 2, 4", 'F_BOLD8', tx, 48, 0);
  textAt("RIGHT = Fill", 'F_BODY', tx, 70, 0);
  textAt("Arrows = Move", 'F_BOLD8', tx, 92, 0);
  textAt("HOME = Exit", 'F_BOLD8', tx, 112, 0);
}

function renderDungeon() {
  clearDisplay(1);
  drawHeader("DUNGEON", "HP: " + state.dungeon.hp + "/" + state.dungeon.maxHp);
  const ox = 6, oy = 26, cs = 11;
  const m = state.dungeon.map;
  for (let r = 0; r < m.length; r++) {
    for (let c = 0; c < m[r].length; c++) {
      const ch = m[r][c];
      const cx = ox + c * cs, cy = oy + r * cs;
      if (ch === '#') fillRect(cx, cy, cs - 1, cs - 1, 0);
      else if (ch === '@') { fillCircle(cx + 5, cy + 5, 4, 0); }
      else if (ch === 'E') { drawRect(cx + 1, cy + 1, cs - 3, cs - 3, 0); }
      else if (ch === '$') { fillCircle(cx + 5, cy + 5, 2, 0); }
      else if (ch === '>') { drawLine(cx + 2, cy + 2, cx + cs - 2, cy + cs - 2, 0); }
    }
  }
  const tx = ox + 16 * cs + 8;
  textAt("Lvl " + state.dungeon.lvl, 'F_BOLD8', tx, 44, 0);
  textAt("@ Hero", 'F_BODY', tx, 64, 0);
  textAt("E Enemy", 'F_BODY', tx, 82, 0);
  textAt("HOME=Exit", 'F_BOLD8', tx, 110, 0);
}

function renderSimon() {
  clearDisplay(1);
  drawHeader("SIMON", "Score " + state.simon.score);
  const cx = 60, cy = 72, r = 40;
  drawCircle(cx, cy, r, 0);
  drawLine(cx - r, cy, cx + r, cy, 0);
  drawLine(cx, cy - r, cx, cy + r, 0);
  if (state.simon.flashCur === 0) fillRect(cx - r + 4, cy - r + 4, r - 6, r - 6, 0);
  else if (state.simon.flashCur === 1) fillRect(cx + 2, cy - r + 4, r - 6, r - 6, 0);

  const tx = cx + r + 20;
  textAt("Watch sequence", 'F_BOLD8', tx, 48, 0);
  textAt("Repeat on keys", 'F_BODY', tx, 70, 0);
  textAt("Arrows = Play", 'F_BOLD8', tx, 92, 0);
  textAt("HOME = Exit", 'F_BOLD8', tx, 112, 0);
}

function renderDice() {
  clearDisplay(1);
  drawHeader("DICE ROLL", "Random 1-6");
  const dx = 40, dy = 32, ds = 64;
  drawRoundRect(dx, dy, ds, ds, 8, 0);
  const val = state.diceVal;
  const dot = (x, y) => fillCircle(dx + x, dy + y, 4, 0);
  if (val % 2 === 1) dot(ds / 2, ds / 2);
  if (val >= 2) { dot(16, 16); dot(ds - 16, ds - 16); }
  if (val >= 4) { dot(ds - 16, 16); dot(16, ds - 16); }
  if (val === 6) { dot(16, ds / 2); dot(ds - 16, ds / 2); }

  const tx = dx + ds + 24;
  textAt("ROLLED: " + val, 'F_NAME12', tx, 56, 0);
  textAt("RIGHT = Roll Again", 'F_BOLD8', tx, 84, 0);
  textAt("HOME = Back", 'F_BOLD8', tx, 108, 0);
}

function renderHiLo() {
  clearDisplay(1);
  drawHeader("HIGHER OR LOWER", "Streak " + state.hilo.score);
  const cx = 50, cy = 72;
  drawRoundRect(cx - 36, cy - 36, 72, 72, 8, 0);
  const numStr = String(state.hilo.cur);
  const tw = textW(numStr, 'F_BANNER');
  textAt(numStr, 'F_BANNER', cx - Math.floor(tw / 2), cy + 14, 0);

  const tx = cx + 54;
  if (state.hilo.over) {
    textAt("GAME OVER!", 'F_NAME10', tx, 52, 0);
    textAt("RIGHT = New Game", 'F_BOLD8', tx, 80, 0);
  } else {
    textAt("UP = Higher", 'F_BOLD8', tx, 50, 0);
    textAt("DOWN = Lower", 'F_BOLD8', tx, 74, 0);
  }
  textAt("HOME = Menu", 'F_BOLD8', tx, 108, 0);
}

function renderClock() {
  clearDisplay(1);
  drawHeader("WORLD CLOCK", "RTC OK");
  const now = new Date();
  const hrs = String(now.getHours()).padStart(2, '0');
  const mins = String(now.getMinutes()).padStart(2, '0');
  const secs = String(now.getSeconds()).padStart(2, '0');
  const timeStr = hrs + ':' + mins + ':' + secs;

  const cx = 54, cy = 72, r = 38;
  drawCircle(cx, cy, r, 0);
  drawCircle(cx, cy, 2, 0);
  for (let a = 0; a < 12; a++) {
    const rad = a * Math.PI / 6;
    drawPixel(cx + Math.floor((r - 3) * Math.sin(rad)), cy - Math.floor((r - 3) * Math.cos(rad)), 0);
  }
  const hRad = (now.getHours() % 12 + now.getMinutes() / 60) * Math.PI / 6;
  const mRad = (now.getMinutes() + now.getSeconds() / 60) * Math.PI / 30;
  const sRad = now.getSeconds() * Math.PI / 30;
  drawLine(cx, cy, cx + Math.floor(20 * Math.sin(hRad)), cy - Math.floor(20 * Math.cos(hRad)), 0);
  drawLine(cx, cy, cx + Math.floor(30 * Math.sin(mRad)), cy - Math.floor(30 * Math.cos(mRad)), 0);
  drawLine(cx, cy, cx + Math.floor(32 * Math.sin(sRad)), cy - Math.floor(32 * Math.cos(sRad)), 0);

  const tx = cx + r + 16;
  textAt(timeStr, 'F_NAME12', tx, 58, 0);
  textAt(now.toDateString(), 'F_BODY', tx, 80, 0);
  textAt("HOME = Back", 'F_BOLD8', tx, 108, 0);
}

function renderStopwatch() {
  clearDisplay(1);
  drawHeader("STOPWATCH", state.stopwatch.running ? "RUNNING" : "STOPPED");
  const totalMs = state.stopwatch.ms;
  const s = Math.floor(totalMs / 1000);
  const m = Math.floor(s / 60);
  const sec = s % 60;
  const cs = Math.floor((totalMs % 1000) / 10);
  const timeStr = String(m).padStart(2, '0') + ':' + String(sec).padStart(2, '0') + '.' + String(cs).padStart(2, '0');

  drawCentered(timeStr, 'F_BANNER', 68, 0);
  drawFastHLine(20, 84, W - 40, 0);
  drawPrompt(state.stopwatch.running ? "RIGHT = Pause" : "RIGHT = Start", "LEFT = Reset", 108);
}

function renderTimer() {
  clearDisplay(1);
  drawHeader("COUNTDOWN TIMER", state.timer.running ? "TICKING" : "SET");
  const s = state.timer.sec;
  const m = Math.floor(s / 60);
  const sec = s % 60;
  const timeStr = String(m).padStart(2, '0') + ':' + String(sec).padStart(2, '0');

  drawCentered(timeStr, 'F_BANNER', 68, 0);
  const bw = W - 40, bh = 6;
  drawRect(20, 82, bw, bh, 0);
  const fw = Math.floor(bw * (s / state.timer.maxSec));
  fillRect(20, 82, fw, bh, 0);
  drawPrompt("RIGHT = Toggle", "HOME = Menu", 108);
}

function renderMusic() {
  clearDisplay(1);
  drawHeader("MUSIC JUKEBOX", "RIGHT=play");
  const LIST_ROWS = 5, LIST_Y0 = 40, LIST_DY = 19;
  for (let r = 0; r < LIST_ROWS; r++) {
    const idx = r;
    if (idx >= MUSIC_TUNES.length) break;
    const y = LIST_Y0 + r * LIST_DY;
    const isSel = (idx === state.musicSel);
    const t = MUSIC_TUNES[idx];
    const nStr = t.notes.length + " n";
    const nw = textW(nStr, 'F_BOLD8');
    if (isSel) {
      fillRect(0, y - 13, W - 8, LIST_DY - 1, 0);
      textAt(t.name, 'F_HEAD', 10, y, 1);
      textAt(nStr, 'F_BOLD8', W - 16 - nw, y, 1);
    } else {
      textAt(t.name, 'F_HEAD', 10, y, 0);
      textAt(nStr, 'F_BOLD8', W - 16 - nw, y, 0);
    }
  }
}

function renderSysInfo() {
  clearDisplay(1);
  drawHeader("SYSTEM & POWER", "ESP32-S3");
  textAt("Chip: ESP32-S3 Dual 240MHz", 'F_BODY', 10, 42, 0);
  textAt("Flash: 4MB Flash / 8MB PSRAM", 'F_BODY', 10, 60, 0);
  textAt("Free Heap: 248.4 KB", 'F_BODY', 10, 78, 0);
  textAt("Uptime: 14m 22s • Boot: 1", 'F_BODY', 10, 96, 0);
  drawPrompt("HOME = Back", "v1.7.3");
}

function renderHwInfo() {
  clearDisplay(1);
  drawHeader("HARDWARE SPECS", "IO BUS");
  textAt("Display: GDEY0213B74 4-Wire SPI", 'F_BODY', 10, 42, 0);
  textAt("SPI Clock: 40 MHz • Bus ID: 2", 'F_BODY', 10, 60, 0);
  textAt("I2C Expansion: Qwiic 400kHz", 'F_BODY', 10, 78, 0);
  textAt("Charger: MCP73831 • LDO: AP2112", 'F_BODY', 10, 96, 0);
  drawPrompt("HOME = Back", "REV C");
}

function renderBattAdv() {
  clearDisplay(1);
  drawHeader("BATTERY DIAGNOSTICS", "4.12 V");
  const gx = 14, gy = 32, gw = 140, gh = 64;
  drawRect(gx, gy, gw, gh, 0);
  for (let x = 0; x < gw; x += 3) {
    const t = x / gw;
    const y = gy + gh - Math.floor(gh * (0.2 + 0.7 * Math.sin(t * 1.5 + 0.5)));
    drawPixel(gx + x, y, 0);
  }
  const tx = gx + gw + 10;
  textAt("88% LiPo", 'F_NAME10', tx, 48, 0);
  textAt("Discharging", 'F_BODY', tx, 68, 0);
  textAt("~28h left", 'F_BOLD8', tx, 88, 0);
  drawPrompt("HOME = Back", "24h Plot");
}

function renderNet() {
  clearDisplay(1);
  drawHeader("WIFI & NETWORK", "ONLINE");
  textAt("SSID: Onetap-HQ-5G", 'F_HEAD', 10, 44, 0);
  textAt("IP: 192.168.1.142", 'F_BODY', 10, 64, 0);
  textAt("Signal: -54 dBm (Excellent)", 'F_BODY', 10, 84, 0);
  textAt("Last Sync: onetaplabs.com 2m ago", 'F_BODY', 10, 102, 0);
  drawPrompt("HOME = Back", "WPA3");
}

function renderSetup() {
  clearDisplay(1);
  drawHeader("WIFI SETUP", "AP MODE");
  const qx = 10, qy = 28, qs = 80;
  drawRect(qx, qy, qs, qs, 0);
  for (let r = 0; r < 8; r++) {
    for (let c = 0; c < 8; c++) {
      if ((r + c) % 2 === 0) fillRect(qx + 3 + c * 9, qy + 3 + r * 9, 7, 7, 0);
    }
  }
  const tx = qx + qs + 10;
  textAt("Join Hotspot:", 'F_BOLD8', tx, 44, 0);
  textAt("Onetap-Badge", 'F_NAME10', tx, 62, 0);
  textAt("Go to 192.168.4.1", 'F_BODY', tx, 82, 0);
  textAt("HOME = Cancel", 'F_BOLD8', tx, 108, 0);
}

function renderPair() {
  clearDisplay(1);
  drawHeader("PAIR BADGE", "BLE / WEB");
  textAt("Go to onetap.com/pair", 'F_BODY', 10, 42, 0);
  const pin = "OT-9942";
  const pw = textW(pin, 'F_NAME12');
  const bx = Math.floor((W - pw - 24) / 2), by = 50, bw = pw + 24, bh = 28;
  fillRoundRect(bx, by, bw, bh, 4, 0);
  textAt(pin, 'F_NAME12', bx + 12, by + 21, 1);
  textAt("Pairing PIN code for your profile", 'F_BOLD8', 10, 96, 0);
  drawPrompt("HOME = Back", "RIGHT = New PIN");
}

function renderI2c() {
  clearDisplay(1);
  drawHeader("I2C BUS SCANNER", "400 kHz");
  textAt("Scanning 0x08 - 0x77...", 'F_BODY', 10, 42, 0);
  const devs = ["0x48: TMP102 Temp Sensor", "0x68: DS3231 Precision RTC"];
  textAt(devs[0], 'F_HEAD', 10, 66, 0);
  textAt(devs[1], 'F_HEAD', 10, 86, 0);
  drawPrompt("HOME = Back", "2 Found");
}

function renderPipeline() {
  clearDisplay(1);
  drawHeader("WORK PIPELINE", "4 open 2m");
  const projs = [
    { name: "Badge Firmware v2", done: 6, total: 8 },
    { name: "Hardware Rev C", done: 2, total: 5 },
    { name: "Design Studio UI", done: 4, total: 4 }
  ];
  for (let i = 0; i < projs.length; i++) {
    const y = 44 + i * 24;
    const p = projs[i];
    textAt(p.name, 'F_HEAD', 10, y, 0);
    const progStr = p.done + "/" + p.total;
    const pw = textW(progStr, 'F_BOLD8');
    textAt(progStr, 'F_BOLD8', W - 14 - pw, y, 0);
    drawRect(10, y + 4, W - 28, 4, 0);
    fillRect(10, y + 4, Math.floor((W - 28) * (p.done / p.total)), 4, 0);
  }
  drawPrompt("RIGHT = Drilldown", "Hold LEFT = Sync");
}

function renderProject() {
  clearDisplay(1);
  drawHeader("PROJECT TASKS", "Badge v2");
  const tasks = [
    { t: "Implement Apple HIG ID Card", due: "Today" },
    { t: "Port Buzzer Synthesizer", due: "Tomorrow" },
    { t: "Zero-Overlap Geometry Tests", due: "3d" }
  ];
  for (let i = 0; i < tasks.length; i++) {
    const y = 42 + i * 22;
    textAt(tasks[i].t, 'F_BODY', 10, y, 0);
    const dw = textW(tasks[i].due, 'F_BOLD8');
    textAt(tasks[i].due, 'F_BOLD8', W - 12 - dw, y, 0);
  }
  drawPrompt("RIGHT = View Task", "HOME = Back");
}

function renderTask() {
  clearDisplay(1);
  drawHeader("TASK DETAILS", "1 of 3");
  drawWrapped("Implement Apple HIG ID Card with zero-overlap geometry and dynamic monogram fitting.", 'F_BODY', 10, 42, W - 20, 16, 3, 0);
  drawFastHLine(10, 92, W - 20, 0);
  textAt("Badge Firmware v2", 'F_BOLD8', 10, 108, 0);
  const statusStr = "Due Today • In Progress";
  const sw = textW(statusStr, 'F_BOLD8');
  textAt(statusStr, 'F_BOLD8', W - 10 - sw, 108, 0);
}

function renderFwup() {
  clearDisplay(1);
  drawHeader("FIRMWARE UPDATE", state.fwPct + "%");
  textAt("Downloading Labs Id v1.7.3...", 'F_NAME10', 10, 48, 0);
  textAt("SHA-256 Verified OK", 'F_BOLD8', 10, 68, 0);
  drawRect(10, 82, W - 20, 8, 0);
  fillRect(12, 84, Math.floor((W - 24) * (state.fwPct / 100)), 4, 0);
  textAt("Do not disconnect power", 'F_BOLD8', 10, 110, 0);
}

// Master Render Dispatcher
let lastScreen = 'home';
function updateSimulation() {
  const scr = state.screen;
  const isChange = (scr !== lastScreen);
  lastScreen = scr;

  if (scr === 'home') renderIdCard();
  else if (scr === 'banner') renderBanner();
  else if (scr === 'auth') renderAuth();
  else if (scr === 'qr') renderQr();
  else if (scr === 'gift') renderGift();
  else if (scr.startsWith('menu')) renderMenuScreen();
  else if (scr === 'settings') renderSettingsScreen();
  else if (scr === 'game_2048') render2048();
  else if (scr === 'game_snake') renderSnake();
  else if (scr === 'game_ttt') renderTTT();
  else if (scr === 'game_ttt2') { state.ttt.mode = '2p'; renderTTT(); }
  else if (scr === 'game_life') renderLife();
  else if (scr === 'game_soko') renderSokoban();
  else if (scr === 'game_picross') renderPicross();
  else if (scr === 'game_dungeon') renderDungeon();
  else if (scr === 'game_simon') renderSimon();
  else if (scr === 'game_dice') renderDice();
  else if (scr === 'game_hilo') renderHiLo();
  else if (scr === 'clock') renderClock();
  else if (scr === 'stopwatch') renderStopwatch();
  else if (scr === 'timer') renderTimer();
  else if (scr === 'music') renderMusic();
  else if (scr === 'sysinfo') renderSysInfo();
  else if (scr === 'hwinfo') renderHwInfo();
  else if (scr === 'battadv') renderBattAdv();
  else if (scr === 'net') renderNet();
  else if (scr === 'setup') renderSetup();
  else if (scr === 'pair') renderPair();
  else if (scr === 'i2c') renderI2c();
  else if (scr === 'pipeline') renderPipeline();
  else if (scr === 'project') renderProject();
  else if (scr === 'task') renderTask();
  else if (scr === 'fwup') renderFwup();

  if (isChange && state.ghostingEnabled) {
    ghostBuffer.set(frameBuffer);
  }

  blitToScreen();
  updateCppOutputs();
  updateActiveChips();
}

function blitToScreen() {
  const canvas = document.getElementById('epaperCanvas');
  if (!canvas) return;
  const ctx = canvas.getContext('2d');
  const imgData = ctx.createImageData(W, H);
  const data = imgData.data;

  const bgR = 234, bgG = 230, bgB = 223;
  const inkR = 20, inkG = 20, inkB = 20;
  const ghostFactor = state.ghostingEnabled ? state.ghostIntensity : 0;

  for (let i = 0; i < W * H; i++) {
    const px = frameBuffer[i];
    const gp = ghostBuffer[i];
    let r = px ? bgR : inkR;
    let g = px ? bgG : inkG;
    let b = px ? bgB : inkB;

    if (px === 1 && gp === 0 && ghostFactor > 0) {
      r = Math.floor(r * (1 - ghostFactor) + inkR * ghostFactor);
      g = Math.floor(g * (1 - ghostFactor) + inkG * ghostFactor);
      b = Math.floor(b * (1 - ghostFactor) + inkB * ghostFactor);
    }

    const idx = i * 4;
    data[idx] = r;
    data[idx + 1] = g;
    data[idx + 2] = b;
    data[idx + 3] = 255;
  }
  ctx.putImageData(imgData, 0, 0);
}

function applyZoom() {
  const scale = state.zoom;
  const canvas = document.getElementById('epaperCanvas');
  const overlay = document.getElementById('overlayCanvas');
  if (!canvas || !overlay) return;
  const w = Math.round(W * scale);
  const h = Math.round(H * scale);
  canvas.style.width = w + 'px';
  canvas.style.height = h + 'px';
  overlay.style.width = w + 'px';
  overlay.style.height = h + 'px';
  const vz = document.getElementById('valZoom');
  if (vz) vz.innerText = scale.toFixed(1) + 'x';
}

function triggerEinkRefresh() {
  const canvas = document.getElementById('epaperCanvas');
  if (!canvas) return;
  const ctx = canvas.getContext('2d');
  ctx.fillStyle = '#000000'; ctx.fillRect(0, 0, W, H);
  playTone(2400, 40);
  setTimeout(() => {
    ctx.fillStyle = '#FFFFFF'; ctx.fillRect(0, 0, W, H);
    setTimeout(() => {
      ghostBuffer.set(frameBuffer);
      blitToScreen();
      showToast('E-Ink full waveform refresh completed');
    }, 120);
  }, 100);
}

// ==========================================
// AUDIO SYNTHESIZER (ESP32 MAGNETIC BUZZER)
// ==========================================

let audioCtx = null;
function getAudioContext() {
  if (!audioCtx) {
    audioCtx = new (window.AudioContext || window.webkitAudioContext)();
  }
  if (audioCtx.state === 'suspended') audioCtx.resume();
  return audioCtx;
}

function playTone(freq, durationMs = 50) {
  if (!state.soundEnabled) return;
  try {
    const ctx = getAudioContext();
    const osc = ctx.createOscillator();
    const gain = ctx.createGain();
    const filter = ctx.createBiquadFilter();

    filter.type = 'bandpass';
    filter.frequency.value = 2730;
    filter.Q.value = 3.5;

    osc.type = 'square';
    osc.frequency.value = freq;

    const vol = state.volume * 0.25;
    gain.gain.setValueAtTime(vol, ctx.currentTime);
    gain.gain.exponentialRampToValueAtTime(0.001, ctx.currentTime + durationMs / 1000);

    osc.connect(filter);
    filter.connect(gain);
    gain.connect(ctx.destination);

    osc.start();
    osc.stop(ctx.currentTime + durationMs / 1000);
  } catch (e) {}
}

let tuneTimeout = null;
function playTune(tuneIdx) {
  clearTimeout(tuneTimeout);
  const t = MUSIC_TUNES[tuneIdx % MUSIC_TUNES.length];
  const notes = t.notes;
  let i = 0;
  function step() {
    if (i >= notes.length) return;
    const n = notes[i++];
    if (n.hz > 0) {
      playTone(n.hz, n.ms);
    }
    tuneTimeout = setTimeout(step, n.ms + 30);
  }
  step();
  showToast("Playing: " + t.name);
  const np = document.getElementById('nowPlayingText');
  if (np) np.innerText = "Now Playing: " + t.name;
}

// ==========================================
// PHYSICAL HARDWARE BUTTONS INTERACTION
// ==========================================

function handleButton(key, isLongPress = false) {
  playTone(isLongPress ? 2200 : 2730, isLongPress ? 80 : 30);
  highlightButton(key);

  const scr = state.screen;

  if (isLongPress && key === 'HOME') {
    state.screen = 'home';
    showToast('Returned to ID Card Home');
    updateSimulation();
    return;
  }

  if (scr === 'home') {
    if (key === 'DOWN') { state.screen = 'menu_root'; state.menuId = 'root'; }
    else if (key === 'LEFT') { state.screen = 'pipeline'; }
    else if (key === 'HOME') { triggerEinkRefresh(); }
  }
  else if (scr.startsWith('menu')) {
    const m = MENUS[state.menuId] || MENUS.root;
    const v = state.menuViews[state.menuId] || { sel: 0, top: 0 };
    if (key === 'UP') {
      v.sel = (v.sel - 1 + m.items.length) % m.items.length;
      if (v.sel < v.top) v.top = v.sel;
      if (v.sel >= v.top + 5) v.top = v.sel - 4;
    } else if (key === 'DOWN') {
      v.sel = (v.sel + 1) % m.items.length;
      if (v.sel < v.top) v.top = v.sel;
      if (v.sel >= v.top + 5) v.top = v.sel - 4;
    } else if (key === 'RIGHT') {
      const selItem = m.items[v.sel];
      if (selItem === '< Back') {
        if (m.parent) { state.menuId = m.parent; state.screen = 'menu_' + m.parent; }
        else state.screen = 'home';
      }
      else if (selItem === 'Pipeline') state.screen = 'pipeline';
      else if (selItem === 'Games') { state.menuId = 'games'; state.screen = 'menu_games'; }
      else if (selItem === 'Tools') { state.menuId = 'tools'; state.screen = 'menu_tools'; }
      else if (selItem === 'Settings') state.screen = 'settings';
      else if (selItem === 'Card') { state.menuId = 'card'; state.screen = 'menu_card'; }
      else if (selItem === 'Time') { state.menuId = 'time'; state.screen = 'menu_time'; }
      else if (selItem === 'Network') { state.menuId = 'net'; state.screen = 'menu_net'; }
      else if (selItem === 'System') { state.menuId = 'sys'; state.screen = 'menu_sys'; }
      else if (selItem === '2048') state.screen = 'game_2048';
      else if (selItem === 'Snake') { state.screen = 'game_snake'; resetSnake(); }
      else if (selItem === 'Tic-Tac-Toe') { state.menuId = 'ttt'; state.screen = 'menu_ttt'; }
      else if (selItem === 'vs Smart AI') { state.screen = 'game_ttt'; state.ttt.mode = 'ai'; resetTTT(); }
      else if (selItem === '2-Player Badge') { state.screen = 'game_ttt2'; state.ttt.mode = '2p'; resetTTT(); }
      else if (selItem === 'Game of Life') state.screen = 'game_life';
      else if (selItem === 'Sokoban') state.screen = 'game_soko';
      else if (selItem === 'Picross') state.screen = 'game_picross';
      else if (selItem === 'Dungeon') state.screen = 'game_dungeon';
      else if (selItem === 'Simon') state.screen = 'game_simon';
      else if (selItem === 'Dice Roll') { state.screen = 'game_dice'; rollDice(); }
      else if (selItem === 'Higher / Lower') state.screen = 'game_hilo';
      else if (selItem === 'World Clock') state.screen = 'clock';
      else if (selItem === 'Stopwatch') state.screen = 'stopwatch';
      else if (selItem === 'Countdown Timer') state.screen = 'timer';
      else if (selItem === 'Music') state.screen = 'music';
      else if (selItem === 'ID Card') state.screen = 'home';
      else if (selItem === 'Badge Banner') state.screen = 'banner';
      else if (selItem === 'Auth Mark') state.screen = 'auth';
      else if (selItem === 'QR Codes') state.screen = 'qr';
      else if (selItem === 'WiFi Status') state.screen = 'net';
      else if (selItem === 'WiFi Setup AP') state.screen = 'setup';
      else if (selItem === 'Pair Badge') state.screen = 'pair';
      else if (selItem === 'Check for Update') state.screen = 'fwup';
      else if (selItem === 'Power / Build Info') state.screen = 'sysinfo';
      else if (selItem === 'Hardware Specs') state.screen = 'hwinfo';
      else if (selItem === 'Battery Detail') state.screen = 'battadv';
      else if (selItem === 'I2C Bus Scan') state.screen = 'i2c';
    } else if (key === 'LEFT' || key === 'HOME') {
      if (m.parent) { state.menuId = m.parent; state.screen = 'menu_' + m.parent; }
      else state.screen = 'home';
    }
  }
  else if (scr === 'settings') {
    if (key === 'UP') {
      state.settingsSel = (state.settingsSel - 1 + SETTINGS_ITEMS.length) % SETTINGS_ITEMS.length;
      if (state.settingsSel < state.settingsTop) state.settingsTop = state.settingsSel;
      if (state.settingsSel >= state.settingsTop + 5) state.settingsTop = state.settingsSel - 4;
    } else if (key === 'DOWN') {
      state.settingsSel = (state.settingsSel + 1) % SETTINGS_ITEMS.length;
      if (state.settingsSel < state.settingsTop) state.settingsTop = state.settingsSel;
      if (state.settingsSel >= state.settingsTop + 5) state.settingsTop = state.settingsSel - 4;
    } else if (key === 'RIGHT' || key === 'LEFT') {
      const item = SETTINGS_ITEMS[state.settingsSel];
      const delta = key === 'RIGHT' ? 1 : -1;
      const idx = item.options.indexOf(item.val);
      item.val = item.options[(idx + delta + item.options.length) % item.options.length];
      if (item.label === 'Buzzer Sound') state.soundEnabled = (item.val === 'ON');
    } else if (key === 'HOME') {
      state.screen = 'menu_root'; state.menuId = 'root';
    }
  }
  else if (scr === 'game_2048') {
    if (state.game2048.over) {
      if (key === 'RIGHT') { g2048Reset(); updateSimulation(); }
      else if (key === 'HOME') { state.screen = 'menu_games'; state.menuId = 'games'; }
      return;
    }
    const dirMap = { LEFT: 0, RIGHT: 1, UP: 2, DOWN: 3 };
    if (dirMap[key] !== undefined) {
      const before = state.game2048.score;
      if (g2048Do(dirMap[key])) {
        if (state.game2048.score !== before) playTone(2800, 35);
      }
    } else if (key === 'HOME') {
      state.screen = 'menu_games'; state.menuId = 'games';
    }
  }
  else if (scr === 'game_snake') {
    if (key === 'UP' && state.snake.dir !== 2) state.snake.dir = 0;
    else if (key === 'RIGHT' && state.snake.dir !== 3) {
      if (state.snake.dead) resetSnake();
      else state.snake.dir = 1;
    }
    else if (key === 'DOWN' && state.snake.dir !== 0) state.snake.dir = 2;
    else if (key === 'LEFT' && state.snake.dir !== 1) state.snake.dir = 3;
    else if (key === 'HOME') { state.screen = 'menu_games'; state.menuId = 'games'; }
  }
  else if (scr === 'game_ttt' || scr === 'game_ttt2') {
    handleTTTKey(key);
  }
  else if (scr === 'game_life') {
    if (key === 'RIGHT') stepLife();
    else if (key === 'DOWN') state.life.running = !state.life.running;
    else if (key === 'HOME') { state.screen = 'menu_games'; state.menuId = 'games'; }
  }
  else if (scr === 'game_soko') {
    if (key === 'HOME') { state.screen = 'menu_games'; state.menuId = 'games'; }
    else { state.soko.moves++; }
  }
  else if (scr === 'game_dice') {
    if (key === 'HOME') { state.screen = 'menu_games'; state.menuId = 'games'; }
    else rollDice();
  }
  else if (scr === 'game_hilo') {
    handleHiLoKey(key);
  }
  else if (scr === 'music') {
    if (key === 'UP') state.musicSel = (state.musicSel - 1 + MUSIC_TUNES.length) % MUSIC_TUNES.length;
    else if (key === 'DOWN') state.musicSel = (state.musicSel + 1) % MUSIC_TUNES.length;
    else if (key === 'RIGHT') playTune(state.musicSel);
    else if (key === 'HOME') { state.screen = 'menu_tools'; state.menuId = 'tools'; }
  }
  else if (scr === 'stopwatch') {
    if (key === 'RIGHT') {
      state.stopwatch.running = !state.stopwatch.running;
      state.stopwatch.lastTick = performance.now();
    } else if (key === 'LEFT') {
      state.stopwatch.ms = 0; state.stopwatch.running = false;
    } else if (key === 'HOME') { state.screen = 'menu_time'; state.menuId = 'time'; }
  }
  else if (scr === 'timer') {
    if (key === 'RIGHT') {
      state.timer.running = !state.timer.running;
      state.timer.lastTick = performance.now();
    } else if (key === 'HOME') { state.screen = 'menu_time'; state.menuId = 'time'; }
  }
  else if (scr === 'gift') {
    if (key === 'RIGHT') state.giftCard = (state.giftCard + 1) % 5;
    else if (key === 'LEFT') state.giftCard = (state.giftCard - 1 + 5) % 5;
    else if (key === 'HOME') state.screen = 'home';
  }
  else if (scr === 'pipeline') {
    if (key === 'RIGHT') state.screen = 'project';
    else if (key === 'HOME') state.screen = 'home';
  }
  else if (scr === 'project') {
    if (key === 'RIGHT') state.screen = 'task';
    else if (key === 'HOME' || key === 'LEFT') state.screen = 'pipeline';
  }
  else if (scr === 'task') {
    if (key === 'HOME' || key === 'LEFT') state.screen = 'project';
  }
  else {
    if (key === 'HOME' || key === 'LEFT') state.screen = 'home';
  }

  updateSimulation();
}

function highlightButton(btnKey) {
  const map = { HOME: 'btnHwHome', LEFT: 'btnHwLeft', UP: 'btnHwUp', DOWN: 'btnHwDown', RIGHT: 'btnHwRight' };
  const el = document.getElementById(map[btnKey]);
  if (el) {
    el.classList.add('active-press');
    setTimeout(() => el.classList.remove('active-press'), 120);
  }
}

// Snake Game Engine
function resetSnake() {
  state.snake.x = [10, 9, 8];
  state.snake.y = [5, 5, 5];
  state.snake.len = 3;
  state.snake.dir = 1;
  state.snake.score = 0;
  state.snake.dead = false;
}

function stepSnake() {
  if (state.screen !== 'game_snake' || state.snake.dead) return;
  const s = state.snake;
  let nx = s.x[0], ny = s.y[0];
  if (s.dir === 0) ny--;
  else if (s.dir === 1) nx++;
  else if (s.dir === 2) ny++;
  else if (s.dir === 3) nx--;

  if (nx < 0 || nx >= 22 || ny < 0 || ny >= 11) { s.dead = true; playTone(400, 150); updateSimulation(); return; }
  for (let i = 0; i < s.len; i++) {
    if (s.x[i] === nx && s.y[i] === ny) { s.dead = true; playTone(400, 150); updateSimulation(); return; }
  }

  s.x.unshift(nx);
  s.y.unshift(ny);
  if (nx === s.fx && ny === s.fy) {
    s.score += 10;
    if (s.score > s.best) s.best = s.score;
    s.len++;
    s.fx = Math.floor(Math.random() * 20);
    s.fy = Math.floor(Math.random() * 10);
    playTone(1800, 40);
  } else {
    s.x.pop();
    s.y.pop();
  }
  updateSimulation();
}
setInterval(stepSnake, 240);

// TicTacToe Game Engine
function resetTTT() {
  state.ttt.grid.fill(0);
  state.ttt.cur = 4;
  state.ttt.winner = 0;
  state.ttt.turn = 1;
}

function handleTTTKey(key) {
  const t = state.ttt;
  if (t.winner !== 0) {
    if (key === 'HOME') { state.screen = 'menu_games'; state.menuId = 'games'; }
    else if (key === 'RIGHT') resetTTT();
    return;
  }
  if (key === 'LEFT') t.cur = (t.cur % 3 === 0) ? t.cur + 2 : t.cur - 1;
  else if (key === 'RIGHT') t.cur = (t.cur % 3 === 2) ? t.cur - 2 : t.cur + 1;
  else if (key === 'UP') t.cur = (t.cur - 3 + 9) % 9;
  else if (key === 'DOWN') t.cur = (t.cur + 3) % 9;
  else if (key === 'HOME' || key === 'RIGHT') {
    if (t.grid[t.cur] === 0) {
      t.grid[t.cur] = t.turn;
      checkTTT();
      if (t.winner === 0 && t.mode === 'ai') {
        const empties = [];
        for (let i = 0; i < 9; i++) if (t.grid[i] === 0) empties.push(i);
        if (empties.length > 0) {
          const pick = empties[Math.floor(Math.random() * empties.length)];
          t.grid[pick] = 2;
          checkTTT();
        }
      } else if (t.winner === 0 && t.mode === '2p') {
        t.turn = 3 - t.turn;
      }
    }
  }
}

function checkTTT() {
  const g = state.ttt.grid;
  const wins = [[0,1,2],[3,4,5],[6,7,8],[0,3,6],[1,4,7],[2,5,8],[0,4,8],[2,4,6]];
  for (const [a,b,c] of wins) {
    if (g[a] && g[a] === g[b] && g[a] === g[c]) {
      state.ttt.winner = g[a];
      playTone(g[a] === 1 ? 2400 : 800, 100);
      return;
    }
  }
  if (g.every(x => x !== 0)) state.ttt.winner = 3;
}

function stepLife() {
  const g = state.life.grid;
  const next = Array.from({length: 18}, () => new Uint8Array(40));
  for (let y = 0; y < 18; y++) {
    for (let x = 0; x < 40; x++) {
      let count = 0;
      for (let dy = -1; dy <= 1; dy++) {
        for (let dx = -1; dx <= 1; dx++) {
          if (dx === 0 && dy === 0) continue;
          const ny = (y + dy + 18) % 18, nx = (x + dx + 40) % 40;
          if (g[ny][nx]) count++;
        }
      }
      if (g[y][x] && (count === 2 || count === 3)) next[y][x] = 1;
      else if (!g[y][x] && count === 3) next[y][x] = 1;
    }
  }
  state.life.grid = next;
  state.life.gen++;
}

setInterval(() => {
  if (state.screen === 'game_life' && state.life.running) {
    stepLife();
    updateSimulation();
  }
}, 300);

function rollDice() {
  state.diceVal = Math.floor(Math.random() * 6) + 1;
  playTone(2800, 60);
}

function handleHiLoKey(key) {
  if (state.hilo.over) {
    if (key === 'RIGHT') { state.hilo.cur = 42; state.hilo.score = 0; state.hilo.over = false; }
    else if (key === 'HOME') { state.screen = 'menu_games'; state.menuId = 'games'; }
  } else {
    if (key === 'UP' || key === 'DOWN') {
      const next = Math.floor(Math.random() * 99) + 1;
      const isHigher = next >= state.hilo.cur;
      if ((key === 'UP' && isHigher) || (key === 'DOWN' && !isHigher)) {
        state.hilo.score++;
        playTone(2400, 50);
      } else {
        state.hilo.over = true;
        playTone(600, 150);
      }
      state.hilo.cur = next;
    } else if (key === 'HOME') {
      state.screen = 'menu_games'; state.menuId = 'games';
    }
  }
}

// ==========================================
// PIXEL ART STUDIO & MONOGRAM ENGINE
// ==========================================

let artInverted = false;
let paintTool = 'pencil';
let isPainting = false;
let paintHistory = [];

const paintCanvas = document.getElementById('paintCanvas');
const paintCtx = paintCanvas ? paintCanvas.getContext('2d') : null;

function renderPaintCanvas() {
  if (!paintCtx) return;
  const scaleX = paintCanvas.width / ART_W;
  const scaleY = paintCanvas.height / ART_H;
  
  // Exact visual rendering matching the badge tile (0=black, 1=white)
  for (let y = 0; y < ART_H; y++) {
    for (let x = 0; x < ART_W; x++) {
      paintCtx.fillStyle = customArt[y * ART_W + x] === 1 ? '#EAE6DF' : '#141414';
      paintCtx.fillRect(x * scaleX, y * scaleY, scaleX, scaleY);
    }
  }
  const modeLbl = document.getElementById('canvasModeLabel');
  if (modeLbl) {
    modeLbl.innerText = artInverted ? 'White Tile • Black Ink' : 'Black Tile • White Ink';
  }
  updateCppArtOutput();
}

function savePaintHistory() {
  paintHistory.push(new Uint8Array(customArt));
  if (paintHistory.length > 20) paintHistory.shift();
}

function setPixelArt(x, y, color) {
  if (x < 0 || x >= ART_W || y < 0 || y >= ART_H) return;
  customArt[y * ART_W + x] = color;
  useCustomArt = true;
}

if (paintCanvas) {
  paintCanvas.addEventListener('mousedown', (e) => {
    savePaintHistory();
    isPainting = true;
    handleCanvasDraw(e);
  });

  window.addEventListener('mouseup', () => { isPainting = false; });

  paintCanvas.addEventListener('mousemove', (e) => {
    const rect = paintCanvas.getBoundingClientRect();
    const x = Math.max(0, Math.min(ART_W - 1, Math.floor((e.clientX - rect.left) / (rect.width / ART_W))));
    const y = Math.max(0, Math.min(ART_H - 1, Math.floor((e.clientY - rect.top) / (rect.height / ART_H))));
    const coordEl = document.getElementById('canvasCoord');
    if (coordEl) coordEl.innerText = `X: ${x}, Y: ${y}`;
    if (isPainting) handleCanvasDraw(e);
  });
}

function handleCanvasDraw(e) {
  if (!paintCanvas) return;
  const rect = paintCanvas.getBoundingClientRect();
  const x = Math.max(0, Math.min(ART_W - 1, Math.floor((e.clientX - rect.left) / (rect.width / ART_W))));
  const y = Math.max(0, Math.min(ART_H - 1, Math.floor((e.clientY - rect.top) / (rect.height / ART_H))));
  
  // When not inverted (black bg = 0): pencil draws 1 (white), eraser draws 0 (black).
  // When inverted (white bg = 1): pencil draws 0 (black ink), eraser draws 1 (white bg).
  let color;
  if (paintTool === 'pencil') {
    color = artInverted ? 0 : 1;
  } else {
    color = artInverted ? 1 : 0;
  }
  setPixelArt(x, y, color);
  renderPaintCanvas();
  updateSimulation();
}

// Preset library: 1 = white drawing on 0 = black tile
const PRESETS = {
  apple: (arr) => {
    arr.fill(0);
    for (let y = 14; y < 74; y++) {
      for (let x = 10; x < 50; x++) {
        const dx = (x - 30) / 16, dy = (y - 44) / 22;
        if (dx*dx + dy*dy <= 1.0) arr[y * ART_W + x] = 1;
      }
    }
    for (let y = 8; y < 18; y++) {
      for (let x = 30; x < 40; x++) {
        if (Math.abs(x - 35) + Math.abs(y - 13) <= 4) arr[y * ART_W + x] = 1;
      }
    }
  },
  onetap: (arr) => {
    arr.fill(0);
    for (let y = 10; y < 78; y++) {
      for (let x = 12; x < 48; x++) {
        if ((x + y) % 6 === 0 || (x - y) % 6 === 0) arr[y * ART_W + x] = 1;
      }
    }
  },
  heart: (arr) => {
    arr.fill(0);
    for (let y = 16; y < 72; y++) {
      for (let x = 10; x < 50; x++) {
        const nx = (x - 30) / 16, ny = -(y - 40) / 16;
        if (Math.pow(nx*nx + ny*ny - 1, 3) - nx*nx * ny*ny*ny <= 0) arr[y * ART_W + x] = 1;
      }
    }
  },
  invader: (arr) => {
    arr.fill(0);
    for (let y = 20; y < 68; y++) {
      for (let x = 14; x < 46; x++) {
        if ((Math.floor(x/4) + Math.floor(y/4)) % 2 === 0) arr[y * ART_W + x] = 1;
      }
    }
  },
  skull: (arr) => {
    arr.fill(0);
    for (let y = 16; y < 60; y++) {
      for (let x = 14; x < 46; x++) {
        const dx = (x - 30) / 14, dy = (y - 36) / 16;
        if (dx*dx + dy*dy <= 1.0) arr[y * ART_W + x] = 1;
      }
    }
    for (let y = 60; y < 72; y++) {
      for (let x = 20; x < 40; x++) {
        if (x % 4 !== 0) arr[y * ART_W + x] = 1;
      }
    }
  },
  chip: (arr) => {
    arr.fill(0);
    for (let y = 20; y < 68; y++) {
      for (let x = 14; x < 46; x++) {
        if (x === 14 || x === 45 || y === 20 || y === 67 || (x > 22 && x < 38 && y > 34 && y < 54)) arr[y * ART_W + x] = 1;
      }
    }
  },
  qr: (arr) => {
    arr.fill(0);
    for (let y = 14; y < 74; y++) {
      for (let x = 6; x < 54; x++) {
        if ((x * y + x * 3) % 4 === 0) arr[y * ART_W + x] = 1;
      }
    }
  }
};

document.querySelectorAll('.preset-chip').forEach(btn => {
  btn.addEventListener('click', () => {
    savePaintHistory();
    const p = btn.dataset.preset;
    if (p === 'initials') {
      useCustomArt = false;
      showToast('Switched to Auto-Monogram Initials');
    } else if (PRESETS[p]) {
      artInverted = false;
      PRESETS[p](customArt);
      useCustomArt = true;
      showToast('Loaded preset: ' + p);
    }
    renderPaintCanvas();
    updateSimulation();
  });
});

// Helper for safe element event listener binding
function on(id, ev, fn) {
  const el = document.getElementById(id);
  if (el) el.addEventListener(ev, fn);
}

on('toolPencil', 'click', () => {
  paintTool = 'pencil';
  const p = document.getElementById('toolPencil'), e = document.getElementById('toolEraser');
  if (p) p.classList.add('active');
  if (e) e.classList.remove('active');
});

on('toolEraser', 'click', () => {
  paintTool = 'eraser';
  const p = document.getElementById('toolPencil'), e = document.getElementById('toolEraser');
  if (e) e.classList.add('active');
  if (p) p.classList.remove('active');
});

on('btnClearArt', 'click', () => {
  savePaintHistory();
  const clearColor = artInverted ? 1 : 0;
  customArt.fill(clearColor);
  useCustomArt = true;
  renderPaintCanvas();
  updateSimulation();
  showToast('Cleared canvas');
});

on('btnInvertArt', 'click', () => {
  savePaintHistory();
  artInverted = !artInverted;
  for (let i = 0; i < customArt.length; i++) customArt[i] = 1 - customArt[i];
  useCustomArt = true;
  renderPaintCanvas();
  updateSimulation();
  showToast(artInverted ? 'Inverted: White Tile • Black Ink' : 'Inverted: Black Tile • White Ink');
});

on('btnUndoArt', 'click', () => {
  if (paintHistory.length > 0) {
    const prev = paintHistory.pop();
    customArt.set(prev);
    renderPaintCanvas();
    updateSimulation();
  }
});

// Image Upload Handler
on('btnTriggerUpload', 'click', () => {
  const fi = document.getElementById('imageFileInput');
  if (fi) fi.click();
});

on('imageFileInput', 'change', (e) => {
  const file = e.target.files[0];
  if (!file) return;
  const reader = new FileReader();
  reader.onload = (evt) => {
    const img = new Image();
    img.onload = () => {
      savePaintHistory();
      const tempCanvas = document.createElement('canvas');
      tempCanvas.width = ART_W;
      tempCanvas.height = ART_H;
      const tCtx = tempCanvas.getContext('2d');
      tCtx.drawImage(img, 0, 0, ART_W, ART_H);
      const imgD = tCtx.getImageData(0, 0, ART_W, ART_H).data;
      const threshInput = document.getElementById('inputThreshold');
      const thresh = threshInput ? parseInt(threshInput.value) : 128;
      for (let y = 0; y < ART_H; y++) {
        for (let x = 0; x < ART_W; x++) {
          const idx = (y * ART_W + x) * 4;
          const lum = 0.299 * imgD[idx] + 0.587 * imgD[idx+1] + 0.114 * imgD[idx+2];
          // Bright areas become white (1), dark become black (0)
          customArt[y * ART_W + x] = lum > thresh ? 1 : 0;
        }
      }
      useCustomArt = true;
      renderPaintCanvas();
      updateSimulation();
      showToast('Image converted to 1-bit artwork tile');
    };
    img.src = evt.target.result;
  };
  reader.readAsDataURL(file);
});

// C++ Code Exporter
function updateCppArtOutput() {
  let bytes = [];
  for (let i = 0; i < customArt.length; i += 8) {
    let b = 0;
    for (let bit = 0; bit < 8; bit++) {
      if (customArt[i + bit] === 1) b |= (1 << (7 - bit));
    }
    bytes.push('0x' + b.toString(16).padStart(2, '0'));
  }
  let out = `// 60x88 1-bit Custom Monogram Tile\nconst uint8_t epd_custom_art[${bytes.length}] PROGMEM = {\n  `;
  for (let i = 0; i < bytes.length; i++) {
    out += bytes[i] + ', ';
    if ((i + 1) % 12 === 0) out += '\n  ';
  }
  out += '\n};';
  const viewer = document.getElementById('cppArtViewer');
  if (viewer) viewer.innerText = out;
}

function updateCppOutputs() {
  updateCppArtOutput();
  const cpp = `static void drawIdCard() {
  int W = display.width(), H = display.height();
  display.drawRoundRect(0, 0, W, H, ${state.cardR}, GxEPD_BLACK);
  display.fillRoundRect(1, 1, W - 2, 22, 2, GxEPD_BLACK);
  textAt("${state.org}", F_HEAD, 10, 16, GxEPD_WHITE);

  // Micro battery capsule
  const int battW = 22, battH = 10;
  int battX = W - 10 - battW - 2, battY = 6;
  display.drawRoundRect(battX, battY, battW, battH, 2, GxEPD_WHITE);
  display.fillRect(battX + battW, battY + 3, 2, 4, GxEPD_WHITE);

  // Monogram tile (60x88)
  int bx = 7, by = 28, bw = ${state.tileW}, bh = ${state.tileH};
  display.fillRoundRect(bx, by, bw, bh, ${state.tileR}, GxEPD_BLACK);
  display.drawRoundRect(bx + 2, by + 2, bw - 4, bh - 4, ${Math.max(0, state.tileR - 2)}, GxEPD_WHITE);

  // Identity column (Right)
  int x0 = bx + bw + 12, idW = W - x0 - 8;
  const GFXfont* nameFont = fitName("${state.name}", idW);
  textAtFit("${state.name}", nameFont, x0, 52, idW, GxEPD_BLACK);
  const bool twoLine = (int)textW("${state.title}", F_BODY) > idW;
  drawWrapped("${state.title}", F_BODY, x0, twoLine ? 66 : 72, idW, 13, 2);
  display.drawFastHLine(x0, 88, idW, GxEPD_BLACK);

  // Shelf: Badge ID & Year
  int idMax = idW;
  ${state.year ? `char yr[8] = "${state.year}";
  int yw = (int)textW(yr, F_BOLD8);
  textAt(yr, F_BOLD8, x0 + idW - yw, 108, GxEPD_BLACK);
  idMax = idW - yw - 8;` : ''}
  textAtFit("${state.id}", F_BODY, x0, 108, idMax);
}`;
  const idViewer = document.getElementById('cppIdViewer');
  if (idViewer) idViewer.innerText = cpp;
}

on('btnCopyCppArt', 'click', () => {
  const viewer = document.getElementById('cppArtViewer');
  if (viewer) {
    navigator.clipboard.writeText(viewer.innerText);
    showToast('Copied C++ PROGMEM array to clipboard');
  }
});
on('btnCopyCppId', 'click', () => {
  const idViewer = document.getElementById('cppIdViewer');
  if (idViewer) {
    navigator.clipboard.writeText(idViewer.innerText);
    showToast('Copied drawIdCard() implementation to clipboard');
  }
});

function showToast(msg) {
  const c = document.getElementById('toastContainer');
  if (!c) return;
  const t = document.createElement('div');
  t.className = 'toast';
  t.innerText = msg;
  c.appendChild(t);
  setTimeout(() => {
    t.style.opacity = '0';
    setTimeout(() => t.remove(), 250);
  }, 2200);
}

// ==========================================
// FORM INPUTS & EVENT LISTENERS
// ==========================================

const inputMap = {
  inputName: 'name',
  inputTitle: 'title',
  inputId: 'id',
  inputYear: 'year',
  inputOrg: 'org',
  inputBattery: 'battery',
  inputTileW: 'tileW',
  inputTileH: 'tileH',
  inputTileR: 'tileR',
  selectFontMono: 'fontMono',
  inputVol: 'volume'
};

for (const [id, key] of Object.entries(inputMap)) {
  const el = document.getElementById(id);
  if (!el) continue;
  el.addEventListener('input', (e) => {
    let val = e.target.value;
    if (e.target.type === 'range') {
      val = parseInt(val);
      const valEl = document.getElementById('val' + id.replace('input', ''));
      if (valEl) valEl.innerText = val + (id.includes('Vol') || id.includes('Battery') ? '%' : ' px');
    }
    state[key] = val;
    updateSimulation();
  });
}

on('checkCharging', 'change', (e) => {
  state.charging = e.target.checked;
  updateSimulation();
});

// Tab navigation
document.querySelectorAll('.tab-btn').forEach(btn => {
  btn.addEventListener('click', () => {
    document.querySelectorAll('.tab-btn').forEach(b => b.classList.remove('active'));
    document.querySelectorAll('.tab-content').forEach(c => c.style.display = 'none');
    btn.classList.add('active');
    const target = document.getElementById(btn.dataset.tab);
    if (target) target.style.display = 'block';
  });
});

// Screen Jump Chips
document.querySelectorAll('.jump-btn').forEach(btn => {
  btn.addEventListener('click', () => {
    const scr = btn.dataset.goto;
    if (!scr) return;
    if (scr.startsWith('menu_')) {
      state.menuId = scr.replace('menu_', '');
      state.screen = scr;
    } else {
      state.screen = scr;
    }
    if (state.screen === 'game_2048' && state.game2048.grid.every(x => x === 0)) {
      g2048Reset();
    }
    updateSimulation();
  });
});

function updateActiveChips() {
  document.querySelectorAll('.jump-btn').forEach(btn => {
    btn.classList.toggle('active', btn.dataset.goto === state.screen);
  });
  const nameMap = {
    home: 'ID Card (Home)',
    banner: 'Badge Banner',
    auth: 'Auth Mark',
    qr: 'QR Codes',
    gift: 'Story Deck',
    pipeline: 'Work Pipeline',
    project: 'Project Tasks',
    task: 'Task Details',
    game_2048: '2048 Game',
    game_snake: 'Snake Arcade',
    game_ttt: 'Tic-Tac-Toe',
    clock: 'World Clock',
    stopwatch: 'Stopwatch',
    timer: 'Countdown Timer',
    music: 'Music Player',
    sysinfo: 'System & Power',
    hwinfo: 'Hardware Specs',
    battadv: 'Battery Diagnostics',
    net: 'WiFi Network',
    setup: 'WiFi Setup AP',
    pair: 'Pair Badge',
    settings: 'Settings'
  };
  const nameEl = document.getElementById('curScreenName');
  if (nameEl) nameEl.innerText = nameMap[state.screen] || state.screen;
}

// Hardware Button Click & Touch Listeners with Hold Timer
['Home', 'Left', 'Up', 'Down', 'Right'].forEach(k => {
  const btn = document.getElementById('btnHw' + k);
  if (!btn) return;
  const uKey = k.toUpperCase();
  let holdTimer = null;
  let isHeld = false;

  const startPress = (e) => {
    if (e && e.type !== 'mousedown') e.preventDefault();
    isHeld = false;
    if (k === 'Home') {
      const prog = document.getElementById('holdProgHome');
      if (prog) {
        prog.style.transition = 'transform 0.5s linear';
        prog.style.transform = 'scaleX(1)';
      }
    }
    holdTimer = setTimeout(() => {
      isHeld = true;
      handleButton(uKey, true);
    }, 500);
  };

  const endPress = (e) => {
    if (e && e.type !== 'mouseup') e.preventDefault();
    clearTimeout(holdTimer);
    if (k === 'Home') {
      const prog = document.getElementById('holdProgHome');
      if (prog) {
        prog.style.transition = 'none';
        prog.style.transform = 'scaleX(0)';
      }
    }
    if (!isHeld) handleButton(uKey, false);
  };

  const cancelPress = () => {
    clearTimeout(holdTimer);
    if (k === 'Home') {
      const prog = document.getElementById('holdProgHome');
      if (prog) {
        prog.style.transition = 'none';
        prog.style.transform = 'scaleX(0)';
      }
    }
  };

  btn.addEventListener('mousedown', startPress);
  btn.addEventListener('mouseup', endPress);
  btn.addEventListener('mouseleave', cancelPress);
  btn.addEventListener('touchstart', startPress, { passive: false });
  btn.addEventListener('touchend', endPress, { passive: false });
  btn.addEventListener('touchcancel', cancelPress, { passive: false });
});

// Keyboard Listener
window.addEventListener('keydown', (e) => {
  if (['INPUT', 'TEXTAREA', 'SELECT'].includes(document.activeElement.tagName)) return;
  if (e.key === 'ArrowUp') { e.preventDefault(); handleButton('UP'); }
  else if (e.key === 'ArrowDown') { e.preventDefault(); handleButton('DOWN'); }
  else if (e.key === 'ArrowLeft') { e.preventDefault(); handleButton('LEFT'); }
  else if (e.key === 'ArrowRight') { e.preventDefault(); handleButton('RIGHT'); }
  else if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); handleButton('RIGHT'); }
  else if (e.key === 'Escape' || e.key.toLowerCase() === 'h') { e.preventDefault(); handleButton('HOME'); }
  else if (e.key.toLowerCase() === 'm') {
    state.soundEnabled = !state.soundEnabled;
    const mb = document.getElementById('btnMuteSound');
    if (mb) mb.innerText = state.soundEnabled ? '🔊 Sound ON' : '🔇 Muted';
    showToast(state.soundEnabled ? 'Audio unmuted' : 'Audio muted');
  }
});

// Snapshot Export
on('btnSnapshot', 'click', () => {
  const canvas = document.getElementById('epaperCanvas');
  if (!canvas) return;
  const link = document.createElement('a');
  link.download = `onetap_badge_${state.screen}.png`;
  link.href = canvas.toDataURL();
  link.click();
  showToast('Saved badge snapshot PNG');
});

// Zoom button listeners
on('btnZoomIn', 'click', () => {
  state.zoom = Math.min(2.5, state.zoom + 0.25);
  applyZoom();
});
on('btnZoomOut', 'click', () => {
  state.zoom = Math.max(1.0, state.zoom - 0.25);
  applyZoom();
});

// Quick action toolbar
on('btnQuickHome', 'click', () => { state.screen = 'home'; updateSimulation(); });
on('btnQuickMenu', 'click', () => { state.screen = 'menu_root'; state.menuId = 'root'; updateSimulation(); });
on('btnQuickGames', 'click', () => { state.screen = 'menu_games'; state.menuId = 'games'; updateSimulation(); });
on('btnQuickTools', 'click', () => { state.screen = 'menu_tools'; state.menuId = 'tools'; updateSimulation(); });
on('btnFlashWaveform', 'click', triggerEinkRefresh);
on('btnToggleGrain', 'click', () => {
  state.showGrain = !state.showGrain;
  const vp = document.getElementById('viewportContainer');
  if (vp) vp.classList.toggle('with-grain', state.showGrain);
});
on('btnToggleGhost', 'click', () => {
  state.ghostingEnabled = !state.ghostingEnabled;
  const gb = document.getElementById('btnToggleGhost');
  if (gb) gb.classList.toggle('active', state.ghostingEnabled);
  showToast(state.ghostingEnabled ? 'Ghosting enabled' : 'Ghosting disabled');
  updateSimulation();
});
on('btnMuteSound', 'click', () => {
  state.soundEnabled = !state.soundEnabled;
  const mb = document.getElementById('btnMuteSound');
  if (mb) mb.innerText = state.soundEnabled ? '🔊 Sound ON' : '🔇 Muted';
  showToast(state.soundEnabled ? 'Audio unmuted' : 'Audio muted');
});
on('btnCopyFramebuffer', 'click', () => {
  let bytes = [];
  for (let i = 0; i < frameBuffer.length; i += 8) {
    let b = 0;
    for (let bit = 0; bit < 8; bit++) {
      if (frameBuffer[i + bit] === 0) b |= (1 << (7 - bit));
    }
    bytes.push('0x' + b.toString(16).padStart(2, '0'));
  }
  let str = `const uint8_t epd_frame[${bytes.length}] PROGMEM = {\n  ` + bytes.join(', ') + '\n};';
  navigator.clipboard.writeText(str);
  showToast('Copied 250x122 framebuffer to clipboard');
});

// Populate Tunes Jukebox in Tab 4
const tunesCont = document.getElementById('tunesListContainer');
if (tunesCont) {
  MUSIC_TUNES.forEach((t, idx) => {
    const btn = document.createElement('button');
    btn.className = 'jump-btn';
    btn.innerHTML = `<span>${t.name}</span> <span class="tag">${t.notes.length} notes</span>`;
    btn.addEventListener('click', () => playTune(idx));
    tunesCont.appendChild(btn);
  });
}
on('btnPlayTune', 'click', () => playTune(state.musicSel));
on('btnStopTune', 'click', () => {
  clearTimeout(tuneTimeout);
  showToast('Stopped audio playback');
});

// Initial boot
g2048Reset();
applyZoom();
renderPaintCanvas();
updateSimulation();
console.log("Onetap Labs Id E-Paper Simulator ready.");
</script>
</body>
</html>
"""

FULL_HTML = HTML_HEAD + HTML_JS.replace('__FONT_DATA__', font_json)

out1 = os.path.join(ROOT, 'display_previewer.html')
out2 = os.path.join(os.path.dirname(ROOT), 'display_previewer.html')

with open(out1, 'w', encoding='utf8') as f:
    f.write(FULL_HTML)

with open(out2, 'w', encoding='utf8') as f:
    f.write(FULL_HTML)

print(f"Generated clean simulator ({len(FULL_HTML)} bytes) at:\n  {out1}\n  {out2}")
