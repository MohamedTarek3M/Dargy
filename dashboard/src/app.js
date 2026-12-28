(function () {
  const S = {
    view: 'overview',
    renderedView: null,
    dash: null,
    drawer: null,
    items: [],
    cam: null,
    recs: [],
    weights: null,
    events: [],
    settings: null,
    diag: null,
    health: null,
    otaBusy: false,
    ws: null,
    connected: false,
    pin: sessionStorage.getItem('sb_pin') || '',
    invSearch: '',
    invCat: '',
    invSort: 'name',
    invDir: 1,
    evtFilter: '',
    evtSearch: '',
    hoverIdx: -1,
    camMode: 'snapshot',
    booted: false,
    prev: {},
    chartProg: 1,
    chartRaf: 0,
    lastChartKey: '',
    chartPulse: 0,
    modalTimer: 0
  };

  const VIEW_ORDER = ['overview', 'drawer', 'inventory', 'camera', 'sensors', 'events', 'settings'];
  const REDUCED_MQ = window.matchMedia ? window.matchMedia('(prefers-reduced-motion: reduce)') : null;
  const reducedMotion = () => !!(REDUCED_MQ && REDUCED_MQ.matches);
  const _tweens = new Map();
  let _chartRO = null;

  // Performance-First: reflow-free animation replay using rAF
  function restartClass(el, cls) {
    if (!el || reducedMotion()) return;
    el.classList.remove(cls);
    requestAnimationFrame(() => requestAnimationFrame(() => el.classList.add(cls)));
  }

  function flashCell(el, kind = 'flash') {
    if (!el || reducedMotion()) return;
    const cell = el.closest ? el.closest('.readout-cell') : null;
    if (!cell) return;
    cell.classList.remove('flash', 'flash-ok', 'flash-warn');
    requestAnimationFrame(() => requestAnimationFrame(() => cell.classList.add(kind)));
  }

  const OD_DIGITS = '<span>0</span><span>1</span><span>2</span><span>3</span><span>4</span><span>5</span><span>6</span><span>7</span><span>8</span><span>9</span>';

  function rollNum(id, target, fmt, flashMinDelta = 0) {
    const el = $(id);
    if (!el || typeof target !== 'number' || !Number.isFinite(target)) return false;
    const prev = S.prev[id];
    S.prev[id] = target;
    const nextText = fmt(target);
    const changed = prev !== undefined && fmt(prev) !== nextText;
    const shouldFlash = changed && Math.abs(target - prev) >= flashMinDelta;

    if (reducedMotion() || document.hidden) {
      el.dataset.odSig = '';
      el.textContent = nextText;
      return shouldFlash;
    }

    const sig = nextText.replace(/\d/g, 'D');
    if (el.dataset.odSig !== sig) {
      el.dataset.odSig = sig;
      const prevStr = prev !== undefined ? fmt(prev) : '';
      const parts = [];
      let dIdx = 0;
      const prevDigits = prevStr.replace(/\D/g, '');
      const nextDigits = nextText.replace(/\D/g, '');
      for (let i = 0; i < nextText.length; i++) {
        const ch = nextText[i];
        if (ch >= '0' && ch <= '9') {
          const startD = (prev !== undefined && prevDigits.length >= nextDigits.length)
            ? (prevDigits[prevDigits.length - nextDigits.length + dIdx] || ch)
            : (prev !== undefined ? '0' : ch);
          parts.push(`<span class="od-col"><span class="od-reel" style="--d:${startD}" data-target="${ch}">${OD_DIGITS}</span></span>`);
          dIdx++;
        } else {
          parts.push(`<span class="od-sep">${esc(ch)}</span>`);
        }
      }
      el.innerHTML = `<span class="od-wrap" aria-label="${esc(nextText)}">${parts.join('')}</span>`;
      if (prev !== undefined) {
        requestAnimationFrame(() => requestAnimationFrame(() => {
          el.querySelectorAll('.od-reel').forEach((r) => r.style.setProperty('--d', r.dataset.target));
        }));
      }
      return shouldFlash;
    }

    const wrap = el.firstElementChild;
    if (wrap) wrap.setAttribute('aria-label', nextText);
    const reels = el.querySelectorAll('.od-reel');
    let dIdx = 0;
    for (let i = 0; i < nextText.length; i++) {
      const ch = nextText[i];
      if (ch >= '0' && ch <= '9' && reels[dIdx]) {
        if (reels[dIdx].style.getPropertyValue('--d') !== ch) {
          reels[dIdx].style.setProperty('--d', ch);
        }
        dIdx++;
      }
    }
    return shouldFlash;
  }

  function tweenNum(id, target, fmt, dur = 280, flashMinDelta = 0) {
    const el = $(id);
    if (!el || typeof target !== 'number' || !Number.isFinite(target)) return false;
    const prev = S.prev[id];
    S.prev[id] = target;
    if (_tweens.has(id)) {
      cancelAnimationFrame(_tweens.get(id));
      _tweens.delete(id);
    }
    const nextText = fmt(target);
    const changed = prev !== undefined && fmt(prev) !== nextText;
    const shouldFlash = changed && Math.abs(target - prev) >= flashMinDelta;
    if (!changed || reducedMotion() || document.hidden) {
      el.textContent = nextText;
      return shouldFlash;
    }
    const start = performance.now();
    const step = (now) => {
      const t = Math.min(1, (now - start) / dur);
      const eased = 1 - Math.pow(1 - t, 3);
      el.textContent = fmt(prev + (target - prev) * eased);
      if (t < 1) {
        _tweens.set(id, requestAnimationFrame(step));
      } else {
        el.textContent = nextText;
        _tweens.delete(id);
      }
    };
    _tweens.set(id, requestAnimationFrame(step));
    return shouldFlash;
  }

  function setNavIndicator(instant = false) {
    const nav = $('nav-links');
    const ind = $('nav-indicator');
    const active = nav ? nav.querySelector('.nav-btn.active') : null;
    if (!nav || !ind || !active) return;
    const y = active.offsetTop;
    const h = active.offsetHeight;
    if (!h) {
      active.classList.add('no-indicator');
      return;
    }
    nav.querySelectorAll('.nav-btn').forEach((b) => b.classList.remove('no-indicator'));
    if (instant) {
      const prevTrans = ind.style.transition;
      ind.style.transition = 'none';
      ind.style.height = h + 'px';
      ind.style.transform = `translate3d(0, ${y}px, 0)`;
      ind.classList.add('ready');
      requestAnimationFrame(() => { ind.style.transition = prevTrans; });
    } else {
      ind.style.height = h + 'px';
      ind.style.transform = `translate3d(0, ${y}px, 0)`;
      ind.classList.add('ready');
    }
  }

  function setLedGlow(boxEl, on, brightness) {
    if (!boxEl) return;
    const lvl = on ? Math.max(0.18, Math.min(1, (brightness || 80) / 100)) : 0;
    boxEl.style.setProperty('--led-level', lvl.toFixed(2));
  }

  function triggerShutter(boxEl) {
    restartClass(boxEl, 'shutter');
  }

  function setSidebarOpen(open) {
    const sb = $('sidebar');
    const sc = $('sidebar-scrim');
    if (sb) sb.classList.toggle('open', open);
    if (sc) sc.classList.toggle('open', open);
  }

  function eventKey(e) {
    return e ? `${e.ts}|${e.type}|${e.detail}` : '';
  }

  function setBarProgress(barEl, pct) {
    if (!barEl) return;
    barEl.style.setProperty('--p', Math.max(0, Math.min(1, pct / 100)).toFixed(3));
  }

  function syncRangeFill(el) {
    if (!el) return;
    const min = parseFloat(el.min || 0), max = parseFloat(el.max || 100);
    const pct = max > min ? ((parseFloat(el.value || 0) - min) / (max - min)) * 100 : 0;
    el.style.setProperty('--fill', Math.max(0, Math.min(100, pct)).toFixed(1) + '%');
  }

  const TITLES = {
    overview: ['Overview', 'Drawer state, measured load, and recent inventory activity'],
    drawer: ['Drawer controls', 'Scale zeroing, load-cell calibration, and illumination'],
    inventory: ['Inventory', 'Registered items, unit weights, and manual verification'],
    camera: ['Camera & vision', 'ESP32-CAM snapshots and visual classification review'],
    sensors: ['Sensors', 'HX711 load-cell trace, reed switch state, and simulation'],
    events: ['Activity history', 'Chronological drawer, weight, camera, and user log'],
    settings: ['Settings', 'Wi-Fi, filtering, storage health, wireless OTA updates, and backups']
  };

  const EVT_META = {
    quantity_increased: ['Added stock', 'ok'],
    quantity_decreased: ['Removed stock', 'warn'],
    weight_changed: ['Weight changed', 'info'],
    drawer_opened: ['Drawer opened', 'warn'],
    drawer_closed: ['Drawer closed', 'ok'],
    camera_captured: ['Snapshot saved', 'info'],
    manual_correction: ['Count verified', 'ok'],
    verification_required: ['Review needed', 'warn'],
    recognition_verified: ['Vision verified', 'ok'],
    scale_tared: ['Scale zeroed', 'info'],
    sensor_calibrated: ['Scale calibrated', 'ok'],
    sensor_disconnected: ['Cell disconnected', 'err'],
    system_boot: ['Controller boot', 'info'],
    item_added: ['Item added', 'ok'],
    item_removed: ['Item removed', 'warn'],
    ota_updated: ['Firmware updated', 'ok'],
    backup_restored: ['Backup restored', 'info']
  };

  const $ = (id) => document.getElementById(id);
  const esc = (v) => String(v == null ? '' : v).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

  function fmtG(v, digits = 1) {
    const n = Number(v);
    if (!Number.isFinite(n)) return (0).toFixed(digits);
    const s = n.toFixed(digits);
    return /^-0(\.0+)?$/.test(s) ? s.slice(1) : s;
  }

  function fmtTime(ts) {
    if (!ts) return 'None yet';
    if (ts < 1e9) return 'Uptime ' + ts + 's';
    const diff = Math.max(0, Math.floor(Date.now() / 1000 - ts));
    if (diff < 10) return 'Just now';
    if (diff < 60) return diff + 's ago';
    if (diff < 3600) return Math.floor(diff / 60) + 'm ago';
    if (diff < 86400) return Math.floor(diff / 3600) + 'h ago';
    return new Date(ts * 1000).toLocaleDateString();
  }
  function fmtFullTs(ts) {
    if (!ts) return 'Unavailable';
    return ts > 1e9 ? new Date(ts * 1000).toLocaleString() : ('Uptime ' + ts + 's');
  }

  function toast(msg, kind = 'info', ms = 3400) {
    const stack = $('toast-stack');
    const div = document.createElement('div');
    div.className = 'toast ' + kind;
    div.style.setProperty('--toast-ms', ms + 'ms');
    div.textContent = msg;
    stack.appendChild(div);
    let rem = ms, start = performance.now(), timer = 0, closed = false;
    const dismiss = () => {
      if (closed) return;
      closed = true;
      clearTimeout(timer);
      if (reducedMotion()) { div.remove(); return; }
      div.classList.add('leaving');
      setTimeout(() => div.remove(), 190);
    };
    const arm = (d) => { start = performance.now(); timer = setTimeout(dismiss, d); };
    div.onmouseenter = () => { clearTimeout(timer); rem = Math.max(250, rem - (performance.now() - start)); };
    div.onmouseleave = () => { if (!closed) arm(rem); };
    div.onclick = dismiss;
    arm(ms);
  }

  async function withBtnBusy(btn, busyText, fn) {
    if (!btn) return fn();
    const prev = btn.textContent;
    btn.disabled = true;
    btn.classList.add('is-busy');
    btn.textContent = busyText;
    try {
      const res = await fn();
      restartClass(btn, 'btn-flash-ok');
      return res;
    } catch (err) {
      restartClass(btn, 'btn-flash-err');
      throw err;
    } finally {
      btn.classList.remove('is-busy');
      btn.disabled = false;
      btn.textContent = prev;
    }
  }

  async function api(path, opts = {}) {
    const headers = Object.assign({}, opts.headers || {});
    if (S.pin) headers['Authorization'] = 'Bearer ' + S.pin;
    if (opts.json !== undefined) {
      headers['Content-Type'] = 'application/json';
      opts.body = JSON.stringify(opts.json);
    }
    const res = await fetch(path, Object.assign({}, opts, { headers }));
    const ct = res.headers.get('content-type') || '';
    const data = ct.includes('application/json') ? await res.json() : await res.text();
    if (!res.ok) {
      if (res.status === 401) promptPin();
      throw new Error((data && data.error && data.error.message) || ('HTTP ' + res.status));
    }
    return data;
  }

  function openModal(title, html, onBind) {
    clearTimeout(S.modalTimer);
    const bd = $('modal-backdrop');
    $('modal-title').textContent = title;
    $('modal-body').innerHTML = html;
    bd.classList.remove('hidden', 'closing');
    bd.classList.add('entering');
    requestAnimationFrame(() => requestAnimationFrame(() => bd.classList.remove('entering')));
    if (onBind) onBind();
    const first = $('modal-body').querySelector('input, select, textarea, button');
    if (first) setTimeout(() => first.focus(), 20);
  }
  function closeModal() {
    const bd = $('modal-backdrop');
    if (bd.classList.contains('hidden')) return;
    if (reducedMotion()) { bd.classList.add('hidden'); return; }
    bd.classList.add('closing');
    clearTimeout(S.modalTimer);
    S.modalTimer = setTimeout(() => {
      bd.classList.add('hidden');
      bd.classList.remove('closing', 'entering');
    }, 185);
  }
  $('modal-close').onclick = closeModal;
  $('modal-backdrop').onclick = (e) => { if (e.target.id === 'modal-backdrop') closeModal(); };
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') {
      closeModal();
      setSidebarOpen(false);
    }
  });

  function promptPin() {
    openModal('Access PIN', `
      <form id="pin-form">
        <div class="field"><label>PIN or token (kept for this session only)</label>
        <input type="password" id="pin-val" value="${esc(S.pin)}" autocomplete="off"></div>
        <div class="row-gap"><button class="btn btn-sm" type="submit">Save PIN</button>
        <button class="btn-ghost btn-sm" type="button" id="pin-clear">Clear PIN</button></div>
      </form>`, () => {
      $('pin-form').onsubmit = (e) => {
        e.preventDefault();
        S.pin = $('pin-val').value.trim();
        sessionStorage.setItem('sb_pin', S.pin);
        closeModal();
        toast('Access PIN saved', 'ok');
      };
      $('pin-clear').onclick = () => { S.pin = ''; sessionStorage.removeItem('sb_pin'); closeModal(); toast('Access PIN cleared'); };
    });
  }

  function confirmTare() {
    openModal('Zero scale', `
      <p class="small">Set the current drawer load as <strong>0.00 g</strong>? Run this when only your empty tray is on the load cell.</p>
      <div class="row-gap" style="justify-content:flex-end">
        <button class="btn-ghost btn-sm" type="button" id="tare-cancel">Cancel</button>
        <button class="btn btn-sm" type="button" id="tare-confirm">Zero scale</button>
      </div>`, () => {
      $('tare-cancel').onclick = closeModal;
      $('tare-confirm').onclick = () => withBtnBusy($('tare-confirm'), 'Zeroing...', () =>
        api('/api/drawers/drawer-1/tare', { method: 'POST', json: {} })
          .then(() => { closeModal(); toast('Scale zeroed', 'ok'); loadViewData(true); })
          .catch((e) => toast(e.message, 'err'))
      );
    });
  }

  function badge(txt, kind) {
    return `<span class="badge badge-${kind}">${esc(txt)}</span>`;
  }

  function setConn(ok, modeText, pulse = false) {
    const wasOk = S.connected;
    S.connected = ok;
    const dot = $('conn-dot');
    dot.classList.toggle('ok', ok);
    dot.classList.toggle('err', !ok);
    if (pulse || (ok && !wasOk)) restartClass(dot, 'ping');
    $('conn-label').textContent = modeText;
    $('offline-banner').classList.toggle('hidden', ok);
    if (ok) $('sync-label').textContent = 'Synced ' + new Date().toLocaleTimeString();
  }

  function renderTimeline(evts, prevTopKey = null) {
    if (!evts.length) return '<div class="empty-box">No activity events recorded yet.</div>';
    let foundPrev = !prevTopKey;
    return evts.map((e, i) => {
      const k = eventKey(e);
      if (k === prevTopKey) foundPrev = true;
      const isNew = !foundPrev;
      const m = EVT_META[e.type] || [e.type, 'info'];
      return `
        <div class="timeline-item ${m[1]}${isNew ? ' is-new' : ''}" style="--i:${Math.min(i, 10)}">
          <div class="row-gap" style="justify-content:space-between">
            <div class="row-gap">${badge(m[0], m[1])} <span class="xs muted">${esc(e.source)}</span></div>
            <span class="xs muted" title="${esc(fmtFullTs(e.ts))}">${esc(fmtTime(e.ts))}</span>
          </div>
          <div class="small" style="margin-top:.32rem">${esc(e.detail)}</div>
        </div>`;
    }).join('');
  }

  function activeItemOfDrawer() {
    const id = S.dash && S.dash.drawer ? S.dash.drawer.active_item_id : '';
    return (S.items || []).find((i) => i.id === id) || null;
  }

  function updateImgIfNeeded(imgId, url, key) {
    const img = $(imgId);
    if (!img || !url) return;
    if (img.dataset.key !== String(key)) {
      const hadPrev = !!img.dataset.key;
      img.dataset.key = String(key);
      if (hadPrev && !reducedMotion()) {
        img.classList.add('swapping');
        const box = img.closest('.cam-box');
        if (box) triggerShutter(box);
        img.onload = () => img.classList.remove('swapping');
        img.onerror = () => img.classList.remove('swapping');
      }
      img.src = url + (url.includes('?') ? '&' : '?') + 't=' + encodeURIComponent(key);
    }
  }

  // --- OVERVIEW (Quiet divided readout strip + Primary Drawer Hero + Activity) ---
  function renderOverviewShell() {
    return `
      <div class="readout-strip" aria-label="Key telemetry summary">
        <div class="readout-cell">
          <div class="readout-label">Measured weight</div>
          <div class="readout-val" id="k-wt">--</div>
          <div class="readout-sub"><span class="stab-dot" id="k-stab-dot" aria-hidden="true"></span><span id="k-stab">Waiting for load cell</span></div>
          <div class="load-meter" id="k-load-meter" aria-hidden="true"><div id="k-load-bar"></div></div>
        </div>
        <div class="readout-cell">
          <div class="readout-label">Estimated total</div>
          <div class="readout-val" id="k-qty">--</div>
          <div class="readout-sub" id="k-types">--</div>
        </div>
        <div class="readout-cell">
          <div class="readout-label">Drawer door</div>
          <div class="readout-val" id="k-door">--</div>
          <div class="readout-sub" id="k-health">--</div>
        </div>
        <div class="readout-cell">
          <div class="readout-label">Controller host</div>
          <div class="readout-val" style="font-size:1.28rem" id="k-ip">--</div>
          <div class="readout-sub" id="k-heap">--</div>
        </div>
      </div>

      <div class="grid-overview">
        <div class="panel">
          <div class="latch-bar" id="ov-latch" aria-hidden="true"></div>
          <div class="panel-head">
            <div>
              <h2 id="ov-dname">Main Storage Drawer</h2>
              <div class="xs muted" id="ov-dsub">Single-drawer hardware bay</div>
            </div>
            <div class="row-gap">
              <span id="ov-ledbadge"></span>
              <span id="ov-dbadge"></span>
            </div>
          </div>
          <div class="drawer-split">
            <div class="cam-box" id="ov-cam-box">
              <img id="ov-img" class="img-frame hidden" alt="Latest drawer snapshot">
              <div id="ov-img-empty" class="empty-box" style="border:none">No camera snapshot taken yet.<br><br><span class="xs muted">Take a snapshot to inspect drawer contents.</span></div>
              <div class="cam-reticle" aria-hidden="true"></div>
              <div class="cam-scan" aria-hidden="true"></div>
              <span class="cam-tag hidden" id="ov-img-tag"></span>
            </div>
            <div>
              <div class="inset-box" id="ov-active-item">Loading active item...</div>
              <div class="row-gap">
                <button class="btn btn-sm" id="ov-cap" type="button">Take snapshot</button>
                <button class="btn-ghost btn-sm" id="ov-led" type="button">LEDs on</button>
                <button class="btn-ghost btn-sm" id="ov-tare" type="button">Zero scale</button>
              </div>
            </div>
          </div>
          <div class="quick-items">
            <div class="quick-items-head">
              <span class="xs muted"><strong>Registered drawer items</strong></span>
              <button class="link-btn xs" id="ov-manage-inv" type="button" style="color:var(--accent)">Manage inventory</button>
            </div>
            <div class="quick-list" id="ov-item-list"></div>
          </div>
        </div>

        <div class="panel">
          <div class="panel-head">
            <h2>Recent activity</h2>
            <button class="btn-ghost btn-sm" id="ov-all-evts" type="button">View all</button>
          </div>
          <div class="timeline" id="ov-events"></div>
        </div>
      </div>`;
  }

  function patchOverview() {
    const d = S.dash;
    if (!d) return;

    const wtChanged = rollNum('k-wt', d.summary.measured_weight_g, (v) => fmtG(v, 1) + ' g', 0.2);
    if (wtChanged) flashCell($('k-wt'), 'flash');
    $('k-stab').textContent = 'Net ' + fmtG(d.summary.net_weight_g, 1) + ' g (' + (d.drawer.stable ? 'stable' : 'settling') + ')';
    const prevStab = S.prev.ovStab;
    S.prev.ovStab = d.drawer.stable;
    const sdot = $('k-stab-dot');
    if (sdot) {
      sdot.classList.toggle('settling', !d.drawer.stable);
      if (prevStab === false && d.drawer.stable) restartClass(sdot, 'locked');
    }
    const loadPct = Math.max(0, Math.min(100, (d.summary.measured_weight_g / 1000) * 100));
    setBarProgress($('k-load-bar'), loadPct);
    if ($('k-load-meter')) $('k-load-meter').classList.toggle('warn', loadPct > 85);
    if ($('ov-latch')) $('ov-latch').classList.toggle('is-open', !!d.drawer.open);

    const qtyChanged = rollNum('k-qty', d.summary.total_estimated_quantity, (v) => Math.round(v) + ' units', 1);
    if (qtyChanged) flashCell($('k-qty'), 'flash-ok');
    const nv = d.summary.needs_verification_count;
    $('k-types').innerHTML = d.summary.registered_item_types + ' item types' +
      (nv > 0 ? ', <button class="link-btn" id="jump-verify" type="button">' + nv + (nv === 1 ? ' needs review' : ' need review') + '</button>' : '');
    if ($('jump-verify')) $('jump-verify').onclick = () => switchView('inventory');

    const prevDoor = S.prev.ovDoor;
    S.prev.ovDoor = d.drawer.open;
    $('k-door').textContent = d.drawer.open ? 'Open' : 'Closed';
    if (prevDoor !== undefined && prevDoor !== d.drawer.open) {
      flashCell($('k-door'), d.drawer.open ? 'flash-warn' : 'flash-ok');
    }
    $('k-health').textContent = d.source === 'simulated' ? 'Simulated sensor' : ('Sensor ' + d.drawer.sensor_health);

    $('k-ip').textContent = d.system.ip;
    $('k-heap').textContent = d.system.mdns + ' (' + (d.system.free_heap / 1024).toFixed(0) + ' KB free)';

    $('ov-dname').textContent = d.drawer.name;
    $('ov-dbadge').innerHTML = d.drawer.open ? badge('Open', 'warn') : badge('Closed', 'ok');
    if (prevDoor !== undefined && prevDoor !== d.drawer.open) {
      restartClass($('ov-dbadge').firstElementChild, 'state-snap');
    }
    const prevLedKey = S.prev.ovLedKey;
    const ledKey = d.drawer.led_on ? d.drawer.led_brightness : 0;
    S.prev.ovLedKey = ledKey;
    $('ov-ledbadge').innerHTML = d.drawer.led_on
      ? badge('LED ' + d.drawer.led_brightness + '%', 'info')
      : '<span class="badge">LED off</span>';
    if (prevLedKey !== undefined && prevLedKey !== ledKey) {
      restartClass($('ov-ledbadge').firstElementChild, 'state-snap');
    }
    setLedGlow($('ov-cam-box'), d.drawer.led_on, d.drawer.led_brightness);

    if (d.camera.latest_image_url) {
      $('ov-img').classList.remove('hidden');
      $('ov-img-empty').classList.add('hidden');
      $('ov-img-tag').classList.remove('hidden');
      $('ov-img-tag').textContent = fmtTime(d.camera.last_capture_ts);
      updateImgIfNeeded('ov-img', d.camera.latest_image_url, d.camera.last_capture_ts || 1);
    } else {
      $('ov-img').classList.add('hidden');
      $('ov-img-empty').classList.remove('hidden');
      $('ov-img-tag').classList.add('hidden');
    }

    const active = activeItemOfDrawer();
    if (active) {
      const pct = active.min_threshold ? Math.min(100, Math.round((active.quantity / Math.max(1, active.min_threshold * 2)) * 100)) : 100;
      const low = active.min_threshold > 0 && active.quantity <= active.min_threshold;
      $('ov-active-item').innerHTML = `
        <div class="row-gap" style="justify-content:space-between">
          <span class="xs muted">Assigned item</span>
          ${badge(active.category, 'info')}
        </div>
        <div style="font-weight:700;font-size:1.05rem;margin:.25rem 0">${esc(active.name)}</div>
        <div class="stat-pair">
          <div class="stat-mini"><div class="xs muted">Estimated count</div><div class="stat-mini-val">${active.quantity} pcs</div></div>
          <div class="stat-mini"><div class="xs muted">Unit weight</div><div class="stat-mini-val">${active.unit_weight_g.toFixed(2)} g</div></div>
        </div>
        <div class="row-gap xs muted" style="justify-content:space-between;margin-bottom:.3rem">
          <span>${low ? 'Below threshold (min ' + active.min_threshold + ')' : 'Stock healthy (min ' + active.min_threshold + ')'}</span>
          <span>Confidence ${Math.round(active.confidence * 100)}%</span>
        </div>
        <div class="progress ${low ? 'warn' : 'ok'}"><div style="--p:${(pct / 100).toFixed(3)}"></div></div>`;
    } else {
      $('ov-active-item').innerHTML = `<div class="small muted">No item assigned to this drawer yet. Assign one from <strong>Inventory</strong> to enable automatic quantity estimation.</div>`;
    }

    $('ov-led').textContent = d.drawer.led_on ? 'LEDs off' : 'LEDs on';
    const evts = d.recent_events || [];
    const newTop = evts.length ? eventKey(evts[0]) : '';
    const prevTop = S.prev.ovEventTop;
    const evEl = $('ov-events');
    const isEmpty = !evEl.children.length;
    if (prevTop !== newTop || isEmpty) {
      evEl.innerHTML = renderTimeline(evts, isEmpty ? null : prevTop);
      S.prev.ovEventTop = newTop;
    }

    const listEl = $('ov-item-list');
    if (listEl) {
      const items = S.items || [];
      if (!items.length) {
        listEl.innerHTML = '<div class="xs muted">No items registered yet.</div>';
      } else {
        listEl.innerHTML = items.slice(0, 5).map((it) => {
          const low = it.min_threshold > 0 && it.quantity <= it.min_threshold;
          const dotCls = it.needs_verification ? 'warn' : (low ? 'err' : '');
          return `
            <button class="quick-row" type="button" data-jump-item="${esc(it.name)}">
              <div class="quick-row-name">
                <span class="status-dot ${dotCls}"></span>
                <strong>${esc(it.name)}</strong>
                ${it.needs_verification ? badge('Review', 'warn') : (low ? badge('Low', 'err') : '')}
              </div>
              <div class="quick-row-meta">
                <span class="muted xs">${fmtG(it.measured_weight_g, 1)} g</span>
                <strong>${it.quantity} pcs</strong>
              </div>
            </button>`;
        }).join('');
        listEl.querySelectorAll('[data-jump-item]').forEach((row) => {
          row.onclick = () => { S.invSearch = row.dataset.jumpItem; switchView('inventory'); };
        });
      }
    }
  }

  function bindOverview() {
    $('ov-cap').onclick = () => withBtnBusy($('ov-cap'), 'Capturing...', () => {
      triggerShutter($('ov-cam-box'));
      return api('/api/camera/capture', { method: 'POST', json: { drawer_id: 'drawer-1' } })
        .then(() => { toast('Snapshot saved', 'ok'); loadViewData(true); })
        .catch((e) => toast(e.message, 'err'));
    });
    $('ov-tare').onclick = () => confirmTare();
    $('ov-led').onclick = () => withBtnBusy($('ov-led'), 'Updating...', () =>
      api('/api/drawers/drawer-1/lighting', { method: 'POST', json: { on: !(S.dash && S.dash.drawer.led_on) } })
        .then(() => loadViewData(true))
        .catch((e) => toast(e.message, 'err'))
    );
    $('ov-all-evts').onclick = () => switchView('events');
    if ($('ov-manage-inv')) $('ov-manage-inv').onclick = () => switchView('inventory');
  }

  // --- DRAWER ---
  function renderDrawerHtml() {
    const dr = S.drawer;
    if (!dr) return '<div class="panel">Loading drawer telemetry...</div>';
    const imgUrl = dr.last_capture_id ? `/api/camera/captures/${encodeURIComponent(dr.last_capture_id)}.jpg?t=${dr.last_capture_ts || 1}` : '';
    return `
      <div class="grid-2">
        <div class="panel">
          <div class="panel-head">
            <div><h2>${esc(dr.name)}</h2><div class="xs muted">ID: ${esc(dr.id)} (${dr.calibrated ? 'Calibrated' : 'Needs calibration'})</div></div>
            ${dr.open ? badge('Open', 'warn') : badge('Closed', 'ok')}
          </div>
          <div class="grid" style="margin-bottom:.95rem">
            <div class="stat-mini"><div class="xs muted">Measured weight</div><div class="stat-mini-val">${fmtG(dr.measured_weight_g, 2)} g</div></div>
            <div class="stat-mini"><div class="xs muted">Empty tare</div><div class="stat-mini-val">${fmtG(dr.empty_container_g, 2)} g</div></div>
            <div class="stat-mini"><div class="xs muted">Net contents</div><div class="stat-mini-val">${fmtG(dr.net_weight_g, 2)} g</div></div>
            <div class="stat-mini"><div class="xs muted">Estimated count</div><div class="stat-mini-val">${dr.estimated_item_count} pcs</div></div>
          </div>
          <div class="inset-box">
            <div class="row-gap" style="justify-content:space-between;margin-bottom:.45rem">
              <span class="small"><strong>Drawer illumination</strong></span>
              <span class="small muted" id="dr-bright-label">${dr.led_on ? ('On at ' + dr.led_brightness + '%') : 'Off'}</span>
            </div>
            <div class="row-gap">
              <input type="range" id="dr-bright" min="0" max="100" value="${dr.led_on ? dr.led_brightness : 85}" style="flex:1" aria-label="LED brightness percentage">
              <button class="btn-ghost btn-sm" id="dr-led-apply" type="button">Apply</button>
              <button class="btn-ghost btn-sm" id="dr-led-off" type="button">Turn off</button>
            </div>
          </div>
          <p class="muted xs">Sensor health: ${esc(dr.sensor_health)}, raw ADC ${dr.raw_reading}. Last capture: ${esc(fmtFullTs(dr.last_capture_ts))}</p>
          <div class="row-gap" style="margin-top:.8rem">
            <button class="btn btn-sm" id="dr-cap" type="button">Take snapshot</button>
            <button class="btn-ghost btn-sm" id="dr-tare" type="button">Zero scale</button>
            <button class="btn-ghost btn-sm" id="dr-cal" type="button">Calibrate load cell</button>
            <button class="btn-ghost btn-sm" id="dr-ref" type="button">Refresh readings</button>
          </div>
        </div>
        <div class="panel">
          <div class="panel-head"><h2>Latest drawer snapshot</h2><span class="xs muted">${esc(dr.last_capture_id || 'No capture')}</span></div>
          <div class="cam-box" id="dr-cam-box" style="--led-level:${dr.led_on ? Math.max(0.18, dr.led_brightness / 100).toFixed(2) : 0}">
            ${imgUrl ? `<img class="img-frame" src="${imgUrl}" alt="Drawer snapshot">` : `<div class="empty-box" style="border:none">No snapshot stored for this drawer yet.</div>`}
            <div class="cam-reticle" aria-hidden="true"></div>
            <div class="cam-scan" aria-hidden="true"></div>
          </div>
        </div>
      </div>`;
  }

  // --- INVENTORY ---
  function renderInventoryHtml() {
    let rows = S.items.slice();
    if (S.invCat) rows = rows.filter((x) => x.category === S.invCat);
    if (S.invSearch) {
      const q = S.invSearch.toLowerCase();
      rows = rows.filter((x) => (x.name + ' ' + x.description + ' ' + x.category).toLowerCase().includes(q));
    }
    rows.sort((a, b) => {
      const av = a[S.invSort], bv = b[S.invSort];
      return (av > bv ? 1 : av < bv ? -1 : 0) * S.invDir;
    });
    const activeId = S.dash && S.dash.drawer ? S.dash.drawer.active_item_id : '';

    const trs = rows.map((it, idx) => {
      const low = it.min_threshold > 0 && it.quantity <= it.min_threshold;
      return `
      <tr style="--i:${Math.min(idx, 10)}">
        <td>
          <div class="row-gap">
            <strong>${esc(it.name)}</strong>
            ${it.id === activeId ? badge('Assigned', 'info') : ''}
            ${it.needs_verification ? badge('Review needed', 'warn') : ''}
            ${low ? badge('Low stock', 'err') : ''}
          </div>
          <div class="muted xs">${esc(it.description || 'No notes')}${it.ref_image_url ? ` <a href="${esc(it.ref_image_url)}" target="_blank">View photo</a>` : ''}</div>
        </td>
        <td>${badge(it.category, 'info')}</td>
        <td><strong>${it.quantity}</strong> <span class="muted xs">${esc(it.source)}</span></td>
        <td>${fmtG(it.unit_weight_g, 2)} g</td>
        <td>${fmtG(it.measured_weight_g, 1)} g</td>
        <td>${Math.round(it.confidence * 100)}%</td>
        <td class="xs muted" title="${esc(fmtFullTs(it.updated_at))}">${esc(fmtTime(it.updated_at))}</td>
        <td>
          <div class="row-gap">
            <button class="${it.needs_verification ? 'btn-warn' : 'btn-ghost'} btn-sm" data-act="verify" data-id="${esc(it.id)}" type="button">Verify count</button>
            <button class="btn-ghost btn-sm" data-act="edit" data-id="${esc(it.id)}" type="button">Edit</button>
            <button class="btn-ghost btn-sm" data-act="ref" data-id="${esc(it.id)}" type="button">Photo</button>
            <button class="btn-danger btn-sm" data-act="del" data-id="${esc(it.id)}" type="button">Delete</button>
          </div>
        </td>
      </tr>`;
    }).join('');

    return `
      <div class="panel">
        <div class="row-gap" style="justify-content:space-between;margin-bottom:.9rem">
          <div class="row-gap">
            <input id="inv-q" placeholder="Search items by name or note..." value="${esc(S.invSearch)}" style="width:240px" aria-label="Search inventory">
            <select id="inv-cat" style="width:170px" aria-label="Filter by category">
              <option value="">All categories</option>
              ${['Electronics', 'Stationery', 'Tools', 'Miscellaneous', 'Unknown'].map((c) => `<option ${S.invCat === c ? 'selected' : ''}>${c}</option>`).join('')}
            </select>
          </div>
          <button class="btn btn-sm" id="inv-add" type="button">Add item</button>
        </div>
        ${(S.dash && S.dash.hub_mode) ? `<div class="row-gap" style="justify-content:flex-end;margin:-.35rem 0 .65rem"><a class="btn-ghost btn-sm" href="/api/inventory/export.csv" download="dargy-inventory.csv">Export CSV</a></div>` : ''}
        ${rows.length ? `
        <div class="table-wrap rows-fresh"><table>
          <thead><tr>
            ${[['name','Item'],['category','Category'],['quantity','Quantity'],['unit_weight_g','Unit weight'],['measured_weight_g','Total weight'],['confidence','Confidence'],['updated_at','Updated']].map(([k, lbl]) => {
              const cls = S.invSort === k ? ('sort-active' + (S.invDir < 0 ? ' sort-desc' : '')) : '';
              return `<th data-sort="${k}" class="${cls}">${lbl}<span class="sort-chev" aria-hidden="true">▲</span></th>`;
            }).join('')}
            <th>Actions</th>
          </tr></thead>
          <tbody>${trs}</tbody>
        </table></div>` : `<div class="empty-box">No inventory items match the current filter.<br><br><button class="btn btn-sm" id="inv-empty-add" type="button">Add item</button></div>`}
      </div>`;
  }

  // --- CAMERA ---
  function renderCameraHtml() {
    const c = S.cam;
    if (!c) return '<div class="panel">Loading camera telemetry...</div>';
    const isHub = !!(S.dash && S.dash.hub_mode);
    const hasStream = !!(isHub && S.dash.stream_available);
    const mode = hasStream ? S.camMode : (isHub && S.camMode === 'annotated' ? 'annotated' : 'snapshot');
    let frameHtml = `<div class="empty-box" style="border:none">No snapshot captured from ESP32-CAM yet.</div>`;
    let camStateHtml = '';
    const camSub = c.ip ? `${esc(c.camera_model)} · ${esc(c.ip)}` : 'Waiting for camera IP';
    const noSigIcon = `<svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M16 16v1a2 2 0 0 1-2 2H3a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2h2"/><path d="M10.5 5H14a2 2 0 0 1 2 2v3.3l4-2.3v8l-1.5-.9"/><line x1="2" y1="2" x2="22" y2="22"/></svg>`;
    if (mode === 'stream' && hasStream) {
      const offline = !c.online;
      frameHtml = `<img class="img-frame" id="cam-live-img" src="/api/camera/stream?t=${Date.now()}" alt="Live camera stream">`;
      camStateHtml = `
        <div class="cam-state${offline ? ' is-offline' : ''}" id="cam-state-overlay">
          <div class="cam-state-icon">${offline ? noSigIcon : '<div class="cam-spinner"></div>'}</div>
          <div class="cam-state-title" id="cam-state-title">${offline ? 'No signal' : 'Connecting to camera...'}</div>
          <div class="cam-state-sub" id="cam-state-sub">${offline ? 'ESP32-CAM is offline. Waiting for heartbeat...' : camSub}</div>
        </div>`;
    } else if (mode === 'annotated' && c.latest_capture_id) {
      frameHtml = `<img class="img-frame" id="cam-live-img" src="/api/camera/annotated.jpg?t=${c.latest_capture_ts}" alt="Annotated CV capture">`;
    } else if (c.latest_capture_id) {
      frameHtml = `<img class="img-frame" id="cam-live-img" src="/api/camera/latest.jpg?t=${c.latest_capture_ts}" alt="Latest camera capture">`;
    }

    const recStatusLabel = (s) => s === 'needs_verification' ? 'Needs review' : (s ? s.replace(/_/g, ' ').replace(/\b\w/g, (m) => m.toUpperCase()) : 'Unknown');
    const recs = S.recs.map((r, i) => {
      const ok = r.status === 'verified' || r.status === 'matched';
      return `
      <div class="rec-card${ok ? ' ok' : ''}" style="--i:${Math.min(i, 10)}">
        <div class="rec-card-head">
          <div class="rec-card-title">
            <strong class="xs">${esc(r.capture_id)}</strong>
            ${badge(recStatusLabel(r.status), ok ? 'ok' : 'warn')}
            <span class="xs muted">${Math.round(r.confidence * 100)}%</span>
          </div>
          <span class="xs muted" title="${esc(fmtFullTs(r.ts))}">${esc(fmtTime(r.ts))}</span>
        </div>
        <div class="rec-card-cat">${esc(r.predicted_category || 'Unknown')}</div>
        ${r.note ? `<div class="rec-card-note">${esc(r.note)}</div>` : ''}
        <div class="rec-card-meta">
          <div class="rec-card-stats xs muted">
            <span>${esc(r.engine)}</span>
            ${r.object_count_est != null ? `<span>${r.object_count_est} obj</span>` : ''}
          </div>
          ${r.verified_by_user ? badge('Confirmed', 'ok') : `<button class="btn-warn btn-sm" data-rec-verify="${esc(r.id)}" type="button">Confirm</button>`}
        </div>
      </div>`;
    }).join('');

    return `
      <div class="grid-2">
        <div class="panel">
          <div class="panel-head">
            <div><h2>${esc(c.device_id)}</h2><div class="xs muted">${esc(c.camera_model)} at ${esc(c.ip || 'unassigned IP')}</div></div>
            <div class="row-gap">
              ${isHub ? badge('Hub CV', 'info') : ''}
              ${badge(c.online ? 'Online' : 'Offline', c.online ? 'ok' : 'err')}
            </div>
          </div>
          ${isHub ? `
          <div class="row-gap" style="margin-bottom:.65rem;flex-wrap:wrap">
            <button class="${mode === 'snapshot' ? 'btn' : 'btn-ghost'} btn-sm" id="cm-snap" type="button">Snapshot</button>
            ${hasStream ? `<button class="${mode === 'stream' ? 'btn' : 'btn-ghost'} btn-sm" id="cm-live" type="button">Live stream</button>` : ''}
            <button class="${mode === 'annotated' ? 'btn' : 'btn-ghost'} btn-sm" id="cm-ann" type="button">CV overlay</button>
            ${hasStream ? `<button class="${S.fastStream ? 'btn-warn' : 'btn-ghost'} btn-sm" id="cm-fast" type="button" title="Switches live stream to low-res QVGA (q=28) for lowest latency. Snapshots stay full XGA HD.">${S.fastStream ? 'High speed: ON' : 'High speed'}</button>` : ''}
          </div>` : ''}
          <div class="cam-box" id="cam-view-box" style="--led-level:${S.dash && S.dash.drawer && S.dash.drawer.led_on ? Math.max(0.18, S.dash.drawer.led_brightness / 100).toFixed(2) : 0}">${frameHtml}${camStateHtml}<div class="cam-reticle" aria-hidden="true"></div><div class="cam-scan" aria-hidden="true"></div></div>
          <p class="xs muted" style="margin:.65rem 0">Signal: ${c.rssi} dBm, free PSRAM ${(c.free_psram / 1024).toFixed(0)} KB. Vision: <strong>${isHub ? 'Laptop OpenCV + pHash/HSV active' : (c.external_cv_enabled ? (c.external_cv_available ? 'Online' : 'Configured but unreachable') : 'Manual review')}</strong>.</p>
          ${c.last_error ? `<div class="banner banner-err">${esc(c.last_error)}</div>` : ''}
          <div class="row-gap">
            <button class="btn btn-sm" id="cam-cap-btn" type="button">Take snapshot</button>
            ${isHub ? `<button class="btn-ghost btn-sm" id="cam-cv-btn" type="button">Analyze frame</button>` : ''}
          </div>
        </div>
        <div class="panel">
          <div class="panel-head"><h2>Recognition log</h2><span class="xs muted">${S.recs.length} records</span></div>
          ${recs.length ? `<div class="rec-list">${recs}</div>` : `<div class="empty-box">No recognition records yet. Take a snapshot to begin classification review.</div>`}
        </div>
      </div>`;
  }

  // --- SENSORS ---
  function renderSensorsHtml() {
    const d = S.drawer;
    if (!d) return '<div class="panel">Loading sensor telemetry...</div>';
    const isSim = S.dash && S.dash.simulation_mode;
    return `
      <div class="readout-strip">
        <div class="readout-cell"><div class="readout-label">Calibrated weight</div><div class="readout-val" id="sn-wt">${fmtG(d.measured_weight_g, 2)} g</div><div class="readout-sub">Net <span id="sn-net">${fmtG(d.net_weight_g, 2)}</span> g</div></div>
        <div class="readout-cell"><div class="readout-label">Raw HX711 reading</div><div class="readout-val" id="sn-raw">${d.raw_reading}</div><div class="readout-sub">Filtered <span id="sn-filt">${d.filtered_raw}</span></div></div>
        <div class="readout-cell"><div class="readout-label">Scale stability</div><div class="readout-val" id="sn-stab">${d.stable ? 'Stable' : 'Settling'}</div><div class="readout-sub" id="sn-health">Health: ${esc(d.sensor_health)}</div></div>
        <div class="readout-cell"><div class="readout-label">Reed switch</div><div class="readout-val" id="sn-door">${d.open ? 'Open' : 'Closed'}</div><div class="readout-sub" id="sn-conn">${d.sensor_connected ? 'Load cell connected' : 'Load cell disconnected'}</div></div>
      </div>
      <div class="panel">
        <div class="panel-head">
          <h2>Weight history</h2>
          <span class="xs muted" id="sn-hover">Move cursor over chart to inspect samples</span>
        </div>
        <canvas id="weight-chart" class="chart" width="880" height="240"></canvas>
      </div>
      ${isSim ? `
      <div class="panel" style="margin-top:1rem;border-color:var(--warn)">
        <div class="panel-head"><h3>Hardware simulator</h3>${badge('Simulation active', 'warn')}</div>
        <div class="row-gap" style="margin-bottom:.6rem">
          <input type="number" step="0.5" id="sim-w" value="${d.measured_weight_g.toFixed(1)}" style="width:130px" aria-label="Simulated weight in grams">
          <button class="btn btn-sm" id="sim-apply-w" type="button">Apply weight</button>
          <button class="btn-ghost btn-sm" id="sim-plus20" type="button">Add 20 g</button>
          <button class="btn-ghost btn-sm" id="sim-minus20" type="button">Remove 20 g</button>
          <button class="btn-ghost btn-sm" id="sim-door" type="button">${d.open ? 'Close drawer' : 'Open drawer'}</button>
          <button class="btn-danger btn-sm" id="sim-disc" type="button">${d.sensor_connected ? 'Disconnect cell' : 'Reconnect cell'}</button>
        </div>
        <div class="xs muted">Updates simulated HX711 load, MC-31 door state, LED illumination, camera captures, and active item quantity.</div>
      </div>` : ''}`;
  }

  function patchSensorsLive() {
    const d = S.drawer;
    if (!d) return;
    if (rollNum('sn-wt', d.measured_weight_g, (v) => fmtG(v, 2) + ' g', 0.2)) flashCell($('sn-wt'), 'flash');
    tweenNum('sn-net', d.net_weight_g, (v) => fmtG(v, 2), 240);
    rollNum('sn-raw', d.raw_reading, (v) => String(Math.round(v)), Infinity);
    if ($('sn-filt')) $('sn-filt').textContent = d.filtered_raw;
    const prevStab = S.prev.snStab;
    S.prev.snStab = d.stable;
    if ($('sn-stab')) $('sn-stab').textContent = d.stable ? 'Stable' : 'Settling';
    if (prevStab !== undefined && prevStab !== d.stable) flashCell($('sn-stab'), d.stable ? 'flash-ok' : 'flash-warn');
    if ($('sn-health')) $('sn-health').textContent = 'Health: ' + d.sensor_health;
    const prevDoor = S.prev.snDoor;
    S.prev.snDoor = d.open;
    if ($('sn-door')) $('sn-door').textContent = d.open ? 'Open' : 'Closed';
    if (prevDoor !== undefined && prevDoor !== d.open) flashCell($('sn-door'), d.open ? 'flash-warn' : 'flash-ok');
    if ($('sn-conn')) $('sn-conn').textContent = d.sensor_connected ? 'Load cell connected' : 'Load cell disconnected';
    if ($('sim-door')) $('sim-door').textContent = d.open ? 'Close drawer' : 'Open drawer';
    if ($('sim-disc')) $('sim-disc').textContent = d.sensor_connected ? 'Disconnect cell' : 'Reconnect cell';

    const pts = S.weights && S.weights.samples;
    const key = pts && pts.length ? `${pts.length}|${pts[pts.length - 1].ts}|${pts[pts.length - 1].weight_g}` : '';
    if (key && key !== S.lastChartKey) {
      const hadPrev = !!S.lastChartKey;
      S.lastChartKey = key;
      if (hadPrev && !reducedMotion()) {
        S.chartPulse = performance.now();
        animateChartTick();
        return;
      }
    }
    drawWeightChart();
  }

  function animateChartReveal() {
    cancelAnimationFrame(S.chartRaf);
    if (reducedMotion() || document.hidden) { S.chartProg = 1; drawWeightChart(); return; }
    S.chartProg = 0;
    const start = performance.now();
    const dur = 420;
    const step = (now) => {
      const t = Math.min(1, (now - start) / dur);
      S.chartProg = 1 - Math.pow(1 - t, 3);
      drawWeightChart();
      if (t < 1) S.chartRaf = requestAnimationFrame(step);
    };
    S.chartRaf = requestAnimationFrame(step);
  }

  function animateChartTick() {
    cancelAnimationFrame(S.chartRaf);
    if (reducedMotion() || document.hidden) { S.chartPulse = 0; drawWeightChart(); return; }
    const start = performance.now();
    const step = (now) => {
      drawWeightChart();
      if (now - start < 620) S.chartRaf = requestAnimationFrame(step);
      else { S.chartPulse = 0; drawWeightChart(); }
    };
    S.chartRaf = requestAnimationFrame(step);
  }

  function drawWeightChart() {
    const canvas = $('weight-chart');
    if (!canvas) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const cssW = Math.max(260, Math.round(canvas.clientWidth || 880));
    const cssH = Math.max(180, Math.round(canvas.clientHeight || 240));
    if (canvas.width !== Math.round(cssW * dpr) || canvas.height !== Math.round(cssH * dpr)) {
      canvas.width = Math.round(cssW * dpr);
      canvas.height = Math.round(cssH * dpr);
    }
    const ctx = canvas.getContext('2d');
    ctx.save();
    ctx.scale(dpr, dpr);
    const isLight = document.documentElement.dataset.theme === 'light';
    const axisText = isLight ? '#1e293b' : '#cbd5e1';
    const W = cssW, H = cssH, padL = 56, padR = 18, padT = 18, padB = 26;
    ctx.clearRect(0, 0, W, H);
    if (!S.weights || !S.weights.samples.length) {
      ctx.fillStyle = axisText;
      ctx.font = '600 13px system-ui, sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No weight samples recorded yet.', W / 2, H / 2);
      ctx.restore();
      return;
    }
    const pts = S.weights.samples;
    const gridCol = isLight ? 'rgba(15,23,42,0.14)' : 'rgba(203,213,225,0.16)';
    const zeroCol = isLight ? 'rgba(4,120,87,0.45)' : 'rgba(52,211,153,0.45)';
    const strokeCol = isLight ? '#0369a1' : '#38bdf8';
    const fillTop = isLight ? 'rgba(3,105,161,0.22)' : 'rgba(56,189,248,0.26)';
    const fillBot = isLight ? 'rgba(3,105,161,0.02)' : 'rgba(56,189,248,0.02)';

    let mn = Math.min(...pts.map((p) => p.weight_g));
    let mx = Math.max(...pts.map((p) => p.weight_g));
    if (mx - mn < 4) { const mid = (mn + mx) / 2; mn = mid - 2; mx = mid + 2; }
    const plotW = W - padL - padR, plotH = H - padT - padB;

    ctx.strokeStyle = gridCol;
    ctx.fillStyle = axisText;
    ctx.font = '600 11px system-ui, sans-serif';
    ctx.lineWidth = 1;
    for (let g = 0; g <= 4; g++) {
      const y = padT + (g / 4) * plotH;
      const val = mx - (g / 4) * (mx - mn);
      ctx.beginPath(); ctx.moveTo(padL, y); ctx.lineTo(W - padR, y); ctx.stroke();
      ctx.fillText(fmtG(val, 1) + ' g', 6, y + 4);
    }

    // Tare / zero baseline reference
    if (mn <= 0 && mx >= 0) {
      const zy = padT + ((mx - 0) / (mx - mn)) * plotH;
      ctx.save();
      ctx.setLineDash([4, 4]);
      ctx.strokeStyle = zeroCol;
      ctx.beginPath(); ctx.moveTo(padL, zy); ctx.lineTo(W - padR, zy); ctx.stroke();
      ctx.restore();
    }

    const coords = pts.map((p, i) => [
      padL + (i / Math.max(1, pts.length - 1)) * plotW,
      padT + ((mx - p.weight_g) / (mx - mn)) * plotH
    ]);

    // Left-to-right GPU-cheap clipped reveal
    const prog = S.chartProg != null ? S.chartProg : 1;
    ctx.save();
    ctx.beginPath();
    ctx.rect(padL - 2, 0, (plotW + 8) * prog, H);
    ctx.clip();

    const grad = ctx.createLinearGradient(0, padT, 0, H - padB);
    grad.addColorStop(0, fillTop);
    grad.addColorStop(1, fillBot);
    ctx.beginPath();
    ctx.moveTo(coords[0][0], H - padB);
    coords.forEach(([x, y]) => ctx.lineTo(x, y));
    ctx.lineTo(coords[coords.length - 1][0], H - padB);
    ctx.closePath();
    ctx.fillStyle = grad;
    ctx.fill();

    ctx.strokeStyle = strokeCol;
    ctx.lineWidth = 2.4;
    ctx.lineJoin = 'round';
    ctx.lineCap = 'round';
    ctx.beginPath();
    coords.forEach(([x, y], i) => (i === 0 ? ctx.moveTo(x, y) : ctx.lineTo(x, y)));
    ctx.stroke();
    ctx.restore();

    // Live terminal dot & packet pulse ring
    if (prog >= 0.99) {
      const [lx, ly] = coords[coords.length - 1];
      if (S.chartPulse > 0) {
        const pt = Math.min(1, (performance.now() - S.chartPulse) / 620);
        ctx.save();
        ctx.strokeStyle = strokeCol;
        ctx.globalAlpha = (1 - pt) * 0.75;
        ctx.lineWidth = 2;
        ctx.beginPath(); ctx.arc(lx, ly, 4 + pt * 12, 0, Math.PI * 2); ctx.stroke();
        ctx.restore();
      }
      ctx.fillStyle = strokeCol;
      ctx.beginPath(); ctx.arc(lx, ly, 3.8, 0, Math.PI * 2); ctx.fill();
    }

    if (S.hoverIdx >= 0 && S.hoverIdx < coords.length) {
      const [hx, hy] = coords[S.hoverIdx];
      const sp = pts[S.hoverIdx];
      ctx.strokeStyle = axisText;
      ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(hx, padT); ctx.lineTo(hx, H - padB); ctx.stroke();
      ctx.fillStyle = isLight ? '#ffffff' : '#080a0f';
      ctx.strokeStyle = strokeCol;
      ctx.lineWidth = 2.4;
      ctx.beginPath(); ctx.arc(hx, hy, 5.2, 0, Math.PI * 2); ctx.fill(); ctx.stroke();
      const label = `${fmtG(sp.weight_g, 2)} g`;
      ctx.font = '700 11px system-ui, sans-serif';
      const tw = ctx.measureText(label).width + 14;
      const bx = Math.min(W - padR - tw, Math.max(padL, hx - tw / 2));
      const by = Math.max(4, hy - 30);
      ctx.fillStyle = isLight ? '#090d16' : '#f8fafc';
      ctx.beginPath();
      ctx.roundRect ? ctx.roundRect(bx, by, tw, 20, 4) : ctx.rect(bx, by, tw, 20);
      ctx.fill();
      ctx.fillStyle = isLight ? '#f8fafc' : '#090d16';
      ctx.fillText(label, bx + 7, by + 13.5);
      if ($('sn-hover')) $('sn-hover').textContent = `${fmtG(sp.weight_g, 2)} g (raw ${sp.raw}, ${sp.stable ? 'stable' : 'settling'})`;
    } else if ($('sn-hover')) {
      $('sn-hover').textContent = 'Move cursor over chart to inspect samples';
    }
    ctx.restore();
  }

  // --- EVENTS & SETTINGS ---
  function renderEventsHtml() {
    let evts = S.events.slice();
    if (S.evtFilter) evts = evts.filter((e) => e.type === S.evtFilter);
    if (S.evtSearch) {
      const q = S.evtSearch.toLowerCase();
      evts = evts.filter((e) => (e.type + ' ' + e.detail + ' ' + e.source).toLowerCase().includes(q));
    }
    const types = Object.keys(EVT_META);
    return `
      <div class="panel">
        <div class="row-gap" style="justify-content:space-between;margin-bottom:.9rem">
          <div class="row-gap">
            <select id="evt-type" style="width:205px" aria-label="Filter by event type">
              <option value="">All event types</option>
              ${types.map((t) => `<option value="${t}" ${S.evtFilter === t ? 'selected' : ''}>${EVT_META[t][0]}</option>`).join('')}
            </select>
            <input id="evt-q" placeholder="Filter event details..." value="${esc(S.evtSearch)}" style="width:230px" aria-label="Search event details">
          </div>
          <div class="row-gap">
            <span class="xs muted">${evts.length} entries</span>
            ${(S.dash && S.dash.hub_mode) ? `<a class="btn-ghost btn-sm" href="/api/events/export.csv" download="dargy-events.csv">Export CSV</a>` : ''}
          </div>
        </div>
        <div class="timeline timeline-fresh">${renderTimeline(evts)}</div>
      </div>`;
  }

  function renderSettingsHtml() {
    const s = S.settings, dg = S.diag;
    if (!s || !dg) return '<div class="panel">Loading settings...</div>';
    const fsPct = dg.littlefs_total_bytes ? Math.round((dg.littlefs_used_bytes / dg.littlefs_total_bytes) * 100) : 0;
    const heapPct = Math.min(100, Math.round(((327680 - dg.free_heap) / 327680) * 100));

    return `
      <div class="grid-2">
        <form class="panel" id="set-form">
          <div class="panel-head"><h2>Device, Wi-Fi &amp; sensors</h2></div>
          <div class="field"><label for="s-name">Device name</label><input id="s-name" value="${esc(s.device_name)}"></div>
          <div class="grid">
            <div class="field"><label for="s-wmode">Wi-Fi mode</label>
              <select id="s-wmode">${['ap_sta', 'sta', 'ap'].map((m) => `<option ${s.network.mode === m ? 'selected' : ''}>${m}</option>`).join('')}</select>
            </div>
            <div class="field"><label for="s-mdns">Local hostname</label><input id="s-mdns" value="${esc(s.network.mdns_host)}"></div>
          </div>
          <div class="grid">
            <div class="field"><label for="s-ssid">Wi-Fi network (SSID)</label><input id="s-ssid" value="${esc(s.network.sta_ssid)}"></div>
            <div class="field"><label for="s-pass">Wi-Fi password (${s.network.sta_password_configured ? 'Saved' : 'Not set'})</label><input type="password" id="s-pass" placeholder="Leave blank to keep"></div>
          </div>
          <div class="grid">
            <div class="field"><label for="s-alpha">Smoothing alpha (0.05..1)</label><input type="number" step="0.05" id="s-alpha" value="${s.sensor.ema_alpha}"></div>
            <div class="field"><label for="s-dead">Ignore changes under (g)</label><input type="number" step="0.1" id="s-dead" value="${s.sensor.deadband_g}"></div>
            <div class="field"><label for="s-bright">LED brightness (%)</label><input type="number" id="s-bright" value="${s.lighting.default_brightness}"></div>
            <div class="field"><label for="s-ltime">LED auto-off (seconds)</label><input type="number" id="s-ltime" value="${s.lighting.timeout_s}"></div>
          </div>
          <div class="row-gap" style="margin:.4rem 0 .75rem">
            <label><input type="checkbox" id="s-sim" ${s.sensor.simulation_mode ? 'checked' : ''}> Simulation mode</label>
            <label><input type="checkbox" id="s-weight-off" ${s.sensor.weight_sensor_enabled === false ? 'checked' : ''}> Disable weight sensor (AI estimates count &amp; weight)</label>
            <label><input type="checkbox" id="s-extcv" ${s.camera.external_cv_enabled ? 'checked' : ''}> Enable external vision endpoint</label>
          </div>
          <div class="field"><label for="s-cvurl">External vision URL (optional)</label><input id="s-cvurl" value="${esc(s.camera.external_cv_url)}" placeholder="http://192.168.1.50:5055/recognize"></div>
          <div class="field"><label for="s-streammode">Live stream speed mode</label>
            <select id="s-streammode">
              <option value="balanced" ${(s.camera.live_stream_mode || 'balanced') !== 'high_speed' ? 'selected' : ''}>Balanced (VGA, sharper quality)</option>
              <option value="high_speed" ${s.camera.live_stream_mode === 'high_speed' ? 'selected' : ''}>High speed / low latency (QVGA, max FPS)</option>
            </select>
          </div>
          <button class="btn btn-sm" id="s-save-btn" type="submit">Save changes</button>
        </form>

        <div class="panel">
          <div class="panel-head"><h2>Diagnostics &amp; backups</h2>${badge(dg.storage_healthy ? 'Storage healthy' : 'Storage fault', dg.storage_healthy ? 'ok' : 'err')}</div>
          <div class="stat-pair">
            <div class="stat-mini"><div class="xs muted">Uptime &amp; reset</div><div class="stat-mini-val" style="font-size:.95rem">${Math.round(dg.uptime_ms / 1000)}s (${esc(dg.reset_reason)})</div></div>
            <div class="stat-mini"><div class="xs muted">IP &amp; Wi-Fi signal</div><div class="stat-mini-val" style="font-size:.95rem">${esc(dg.ip)} (${dg.wifi_rssi} dBm)</div></div>
          </div>
          <div style="margin:.8rem 0">
            <div class="row-gap xs muted" style="justify-content:space-between;margin-bottom:.28rem">
              <span>Controller memory (${(dg.free_heap / 1024).toFixed(0)} KB free, min ${(dg.min_free_heap / 1024).toFixed(0)} KB)</span>
              <span>${heapPct}%</span>
            </div>
            <div class="progress"><div style="--p:${(heapPct / 100).toFixed(3)}"></div></div>
          </div>
          <div style="margin:.8rem 0">
            <div class="row-gap xs muted" style="justify-content:space-between;margin-bottom:.28rem">
              <span>Flash storage (${(dg.littlefs_used_bytes / 1024).toFixed(1)} / ${(dg.littlefs_total_bytes / 1024).toFixed(1)} KB)</span>
              <span>${fsPct}%</span>
            </div>
            <div class="progress ${fsPct > 80 ? 'warn' : 'ok'}"><div style="--p:${(fsPct / 100).toFixed(3)}"></div></div>
          </div>
          <div class="inset-box xs">Battery monitoring: <strong>Unavailable</strong> — no voltage or current sensing hardware is wired to this controller.</div>
          <div class="row-gap">
            <button class="btn btn-sm" id="bk-down" type="button">Download backup</button>
            <label class="btn-ghost btn-sm" style="cursor:pointer">Restore backup<input type="file" id="bk-file" accept=".json" style="display:none"></label>
          </div>
        </div>
      </div>

      <div class="panel" style="margin-top:1rem">
        <div class="panel-head">
          <h2>Wireless firmware updates (OTA)</h2>
          ${S.dash && S.dash.simulation_mode ? badge('Simulation mode', 'warn') : badge('Dual-slot OTA', 'info')}
        </div>
        ${S.dash && S.dash.hub_mode ? `
        <div class="inset-box" style="margin-bottom:.9rem">
          <div class="row-gap" style="justify-content:space-between;margin-bottom:.45rem">
            <div>
              <strong>Auto-build latest changes &amp; update</strong>
              <div class="xs muted">Compiles current local firmware source with <code>arduino-cli</code> and flashes wirelessly (CAM first when updating both).</div>
            </div>
            <div class="row-gap">
              <button class="btn btn-sm" id="ota-auto-both" type="button"${S.otaBusy ? ' disabled' : ''}>Build &amp; update both</button>
              <button class="btn-ghost btn-sm" id="ota-auto-main" type="button"${S.otaBusy ? ' disabled' : ''}>Main only</button>
              <button class="btn-ghost btn-sm" id="ota-auto-cam" type="button"${S.otaBusy ? ' disabled' : ''}>CAM only</button>
            </div>
          </div>
          <div class="xs muted" id="ota-job-msg">Ready.</div>
          <div class="progress hidden" id="ota-job-prog" style="margin-top:.45rem"><div id="ota-job-bar" style="--p:0"></div></div>
          <pre class="inset-box xs hidden" id="ota-job-log" style="margin:.55rem 0 0;max-height:160px;overflow:auto;white-space:pre-wrap"></pre>
        </div>` : `<div class="inset-box xs muted" style="margin-bottom:.9rem">Automatic build &amp; update requires running the dashboard through Laptop Hub (<code>run_dargy.bat</code>). Manual <code>.bin</code> upload works standalone below.</div>`}
        <div class="grid-2">
          <div class="inset-box" style="margin-bottom:0;display:flex;flex-direction:column">
            <div class="row-gap" style="justify-content:space-between;margin-bottom:.35rem">
              <strong>Main ESP32</strong>
              <div class="row-gap">
                <span class="badge">v${esc(S.health && S.health.firmware_version ? S.health.firmware_version : '?')}</span>
                ${badge(S.dash && S.dash.system.esp32_online ? 'Online' : 'Offline', S.dash && S.dash.system.esp32_online ? 'ok' : 'err')}
              </div>
            </div>
            <p class="xs muted" style="margin:.2rem 0 .65rem">Upload compiled <code>main_controller.ino.bin</code> (max 1.5 MB). Reboots automatically when verified.</p>
            <div class="field" style="margin-top:auto">
              <label class="dropzone" id="ota-main-drop" for="ota-main-file">
                <input type="file" id="ota-main-file" accept=".bin" aria-label="Main ESP32 firmware binary">
                <span class="dropzone-title" id="ota-main-drop-title">Drop main_controller.ino.bin here</span>
                <span class="dropzone-sub" id="ota-main-drop-sub">or click to browse (.bin, max 1.5 MB)</span>
              </label>
            </div>
            <div class="row-gap">
              <button class="btn btn-sm" id="ota-main-btn" type="button"${S.otaBusy ? ' disabled' : ''}>Upload &amp; reboot</button>
              <span class="xs muted" id="ota-main-state"></span>
            </div>
            <div class="progress hidden" id="ota-main-prog" style="margin-top:.55rem"><div id="ota-main-bar" style="--p:0"></div></div>
          </div>

          <div class="inset-box" style="margin-bottom:0;display:flex;flex-direction:column">
            <div class="row-gap" style="justify-content:space-between;margin-bottom:.35rem">
              <strong>ESP32-CAM</strong>
              <div class="row-gap">
                <span class="badge">v${esc(S.cam && S.cam.firmware_version ? S.cam.firmware_version : '?')}</span>
                ${badge(S.cam && S.cam.online ? 'Online' : 'Offline', S.cam && S.cam.online ? 'ok' : 'err')}
              </div>
            </div>
            <p class="xs muted" style="margin:.2rem 0 .5rem">Upload compiled <code>camera_controller.ino.bin</code> (<code>min_spiffs</code>). Proxied through controller; token stays private.</p>
            <div class="field"><label for="ota-cam-ip">Camera IP (auto-detected if online)</label><input id="ota-cam-ip" value="${esc(S.cam && S.cam.ip ? S.cam.ip : '')}" placeholder="e.g. 172.16.147.13"></div>
            <div class="field" style="margin-top:auto">
              <label class="dropzone" id="ota-cam-drop" for="ota-cam-file">
                <input type="file" id="ota-cam-file" accept=".bin" aria-label="ESP32-CAM firmware binary">
                <span class="dropzone-title" id="ota-cam-drop-title">Drop camera_controller.ino.bin here</span>
                <span class="dropzone-sub" id="ota-cam-drop-sub">or click to browse (.bin, min_spiffs)</span>
              </label>
            </div>
            <div class="row-gap">
              <button class="btn btn-sm" id="ota-cam-btn" type="button"${S.otaBusy ? ' disabled' : ''}>Upload &amp; reboot</button>
              <span class="xs muted" id="ota-cam-state"></span>
            </div>
            <div class="progress hidden" id="ota-cam-prog" style="margin-top:.55rem"><div id="ota-cam-bar" style="--p:0"></div></div>
          </div>
        </div>
      </div>`;
  }

  function bindDynamicHandlers() {
    if (S.view === 'overview') bindOverview();
    else if (S.view === 'drawer') {
      $('dr-cap').onclick = () => withBtnBusy($('dr-cap'), 'Capturing...', () => {
        triggerShutter($('dr-cam-box'));
        return api('/api/camera/capture', { method: 'POST', json: { drawer_id: 'drawer-1' } }).then(() => { toast('Snapshot saved', 'ok'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
      });
      const drSlider = $('dr-bright');
      if (drSlider) {
        syncRangeFill(drSlider);
        drSlider.oninput = () => {
          const val = parseInt(drSlider.value, 10) || 0;
          syncRangeFill(drSlider);
          if ($('dr-bright-label')) $('dr-bright-label').textContent = val > 0 ? ('Preview ' + val + '%') : 'Off';
          setLedGlow($('dr-cam-box'), val > 0, val);
        };
      }
      $('dr-led-apply').onclick = () => api('/api/drawers/drawer-1/lighting', { method: 'POST', json: { on: true, brightness: parseInt($('dr-bright').value, 10) } }).then(() => { toast('Lighting updated', 'ok'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
      $('dr-led-off').onclick = () => api('/api/drawers/drawer-1/lighting', { method: 'POST', json: { on: false, brightness: 0 } }).then(() => { toast('Lighting turned off'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
      $('dr-tare').onclick = () => confirmTare();
      $('dr-ref').onclick = () => api('/api/drawers/drawer-1/refresh', { method: 'POST' }).then(() => { toast('Readings refreshed', 'ok'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
      $('dr-cal').onclick = () => openModal('Calibrate load cell', `
        <form id="cal-form"><div class="field"><label for="cal-mass">Place a known weight on the zeroed drawer (grams)</label>
        <input type="number" step="0.1" id="cal-mass" value="500"></div>
        <button class="btn btn-sm" type="submit">Calibrate scale</button></form>`, () => {
        $('cal-form').onsubmit = (e) => {
          e.preventDefault();
          api('/api/drawers/drawer-1/calibrate', { method: 'POST', json: { known_weight_g: parseFloat($('cal-mass').value) } })
            .then(() => { closeModal(); toast('Scale calibrated', 'ok'); loadViewData(true); }).catch((err) => toast(err.message, 'err'));
        };
      });
    } else if (S.view === 'inventory') {
      $('inv-q').oninput = (e) => { S.invSearch = e.target.value; S.renderedView = null; render(false); $('inv-q').focus(); const l = $('inv-q').value.length; $('inv-q').setSelectionRange(l, l); };
      $('inv-cat').onchange = (e) => { S.invCat = e.target.value; S.renderedView = null; render(false); };
      $('inv-add').onclick = () => openItemModal(null);
      if ($('inv-empty-add')) $('inv-empty-add').onclick = () => openItemModal(null);
      document.querySelectorAll('th[data-sort]').forEach((th) => th.onclick = () => {
        if (S.invSort === th.dataset.sort) S.invDir *= -1; else { S.invSort = th.dataset.sort; S.invDir = 1; }
        S.renderedView = null; render(false);
      });
      document.querySelectorAll('[data-act]').forEach((btn) => btn.onclick = () => {
        const item = S.items.find((x) => x.id === btn.dataset.id);
        if (!item) return;
        const act = btn.dataset.act;
        if (act === 'edit') openItemModal(item);
        else if (act === 'del') {
          openModal('Delete item', `<p class="small">Remove <strong>${esc(item.name)}</strong> from inventory?</p><div class="row-gap" style="justify-content:flex-end"><button class="btn-ghost btn-sm" id="dc" type="button">Cancel</button><button class="btn-danger btn-sm" id="dd" type="button">Delete item</button></div>`, () => {
            $('dc').onclick = closeModal;
            $('dd').onclick = () => api('/api/inventory/' + item.id, { method: 'DELETE' }).then(() => { closeModal(); toast('Item deleted', 'ok'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
          });
        } else if (act === 'verify') openVerifyItemModal(item);
        else if (act === 'ref') openRefUploadModal(item);
      });
    } else if (S.view === 'camera') {
      if ($('cm-snap')) $('cm-snap').onclick = () => { S.camMode = 'snapshot'; S.renderedView = null; render(true); };
      if ($('cm-live')) $('cm-live').onclick = () => { S.camMode = 'stream'; S.renderedView = null; render(true); };
      if ($('cm-ann')) $('cm-ann').onclick = () => { S.camMode = 'annotated'; S.renderedView = null; render(true); };
      if ($('cm-fast')) $('cm-fast').onclick = () => {
        const next = !S.fastStream;
        S.fastStream = next;
        api('/api/settings', {
          method: 'PUT',
          json: { camera: { live_stream_mode: next ? 'high_speed' : 'balanced' } }
        }).then(() => {
          toast(next ? 'High speed stream enabled (QVGA, low latency)' : 'Balanced stream enabled (VGA)', 'ok');
          if (S.camMode === 'stream') { S.renderedView = null; render(true); }
        }).catch((e) => toast(e.message, 'err'));
      };
      const camImg = $('cam-live-img');
      const camOverlay = $('cam-state-overlay');
      if (camImg && camOverlay) {
        const showNoSignal = (msg) => {
          camOverlay.classList.remove('hidden');
          camOverlay.classList.add('is-offline');
          const icon = camOverlay.querySelector('.cam-state-icon');
          if (icon) icon.innerHTML = '<svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M16 16v1a2 2 0 0 1-2 2H3a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2h2"/><path d="M10.5 5H14a2 2 0 0 1 2 2v3.3l4-2.3v8l-1.5-.9"/><line x1="2" y1="2" x2="22" y2="22"/></svg>';
          const title = $('cam-state-title');
          const sub = $('cam-state-sub');
          if (title) title.textContent = 'No signal';
          if (sub && msg) sub.textContent = msg;
        };
        const timer = setTimeout(() => {
          if (!camImg.complete || camImg.naturalWidth === 0) {
            showNoSignal('No frame received yet. Retrying automatically...');
          }
        }, 6000);
        camImg.onload = () => {
          clearTimeout(timer);
          camOverlay.classList.add('hidden');
        };
        camImg.onerror = () => {
          clearTimeout(timer);
          showNoSignal('Stream disconnected. Check camera power or Wi-Fi.');
        };
        if (camImg.complete && camImg.naturalWidth > 0) {
          clearTimeout(timer);
          camOverlay.classList.add('hidden');
        }
      }
      if ($('cam-cv-btn')) $('cam-cv-btn').onclick = () => withBtnBusy($('cam-cv-btn'), 'Analyzing...', () => {
        restartClass($('cam-view-box'), 'scanning');
        return api('/api/hub/analyze', { method: 'POST', json: {} }).then((r) => {
          S.camMode = 'annotated';
          toast((r.recognition && r.recognition.note) || 'Frame analyzed', 'ok');
          loadViewData(true);
        }).catch((e) => toast(e.message, 'err'));
      });
      $('cam-cap-btn').onclick = () => withBtnBusy($('cam-cap-btn'), 'Capturing...', () => {
        triggerShutter($('cam-view-box'));
        return api('/api/camera/capture', { method: 'POST', json: { drawer_id: 'drawer-1' } }).then(() => { toast('Snapshot saved', 'ok'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
      });
      document.querySelectorAll('[data-rec-verify]').forEach((b) => b.onclick = () => {
        const recId = b.dataset.recVerify;
        const rec = (S.recs || []).find((x) => x.id === recId) || {};
        const cats = ['Electronics', 'Stationery', 'Tools', 'Miscellaneous'];
        if (rec.predicted_category && rec.predicted_category !== 'Unknown' && !cats.includes(rec.predicted_category)) cats.unshift(rec.predicted_category);
        openModal('Confirm classification', `
          <form id="rec-v-form">
            <div class="field"><label for="rv-cat">Category</label><select id="rv-cat">${cats.map((c) => `<option${c === rec.predicted_category ? ' selected' : ''}>${esc(c)}</option>`).join('')}</select></div>
            <div class="field"><label for="rv-item">Matching inventory item</label><select id="rv-item"><option value="">None</option>${S.items.map((i) => `<option value="${esc(i.id)}"${i.id === rec.predicted_item_id ? ' selected' : ''}>${esc(i.name)}</option>`).join('')}</select></div>
            <label style="display:flex;align-items:center;gap:.45rem;margin:.5rem 0 .8rem;font-size:.86rem"><input type="checkbox" id="rv-saveref" checked> Save this photo as local OpenCV/pHash reference</label>
            <button class="btn btn-sm" type="submit">Confirm</button>
          </form>`, () => {
          $('rec-v-form').onsubmit = (e) => {
            e.preventDefault();
            api(`/api/recognition/${encodeURIComponent(recId)}/verify`, { method: 'POST', json: { category: $('rv-cat').value, item_id: $('rv-item').value, save_reference: $('rv-saveref').checked } })
              .then((r) => { closeModal(); toast(r && r.reference_saved ? 'Confirmed & saved as local reference' : 'Confirmed', 'ok'); loadViewData(true); }).catch((err) => toast(err.message, 'err'));
          };
        });
      });
    } else if (S.view === 'sensors') {
      if (S.drawer) {
        rollNum('sn-wt', S.drawer.measured_weight_g, (v) => fmtG(v, 2) + ' g', Infinity);
        rollNum('sn-raw', S.drawer.raw_reading, (v) => String(Math.round(v)), Infinity);
      }
      animateChartReveal();
      const cv = $('weight-chart');
      if (cv) {
        if (_chartRO) { _chartRO.disconnect(); _chartRO = null; }
        if (window.ResizeObserver) {
          _chartRO = new ResizeObserver(() => { if (S.view === 'sensors') drawWeightChart(); });
          _chartRO.observe(cv);
        }
        cv.onmousemove = (ev) => {
          if (!S.weights || !S.weights.samples.length) return;
          const r = cv.getBoundingClientRect();
          const x = ev.clientX - r.left;
          const rel = Math.max(0, Math.min(1, (x - 56) / Math.max(1, r.width - 74)));
          S.hoverIdx = Math.round(rel * (S.weights.samples.length - 1));
          drawWeightChart();
        };
        cv.onmouseleave = () => { S.hoverIdx = -1; drawWeightChart(); };
      }
      if ($('sim-apply-w')) $('sim-apply-w').onclick = () => api('/api/sim/state', { method: 'POST', json: { weight_g: parseFloat($('sim-w').value) } }).then(() => { toast('Weight updated', 'ok'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
      if ($('sim-plus20')) $('sim-plus20').onclick = () => { const w = (S.drawer ? S.drawer.measured_weight_g : 0) + 20; $('sim-w').value = w.toFixed(1); api('/api/sim/state', { method: 'POST', json: { weight_g: w } }).then(() => loadViewData(true)); };
      if ($('sim-minus20')) $('sim-minus20').onclick = () => { const w = Math.max(0, (S.drawer ? S.drawer.measured_weight_g : 0) - 20); $('sim-w').value = w.toFixed(1); api('/api/sim/state', { method: 'POST', json: { weight_g: w } }).then(() => loadViewData(true)); };
      if ($('sim-door')) $('sim-door').onclick = () => api('/api/sim/state', { method: 'POST', json: { drawer_open: !S.drawer.open } }).then(() => loadViewData(true)).catch((e) => toast(e.message, 'err'));
      if ($('sim-disc')) $('sim-disc').onclick = () => api('/api/sim/state', { method: 'POST', json: { sensor_connected: !S.drawer.sensor_connected } }).then(() => loadViewData(true)).catch((e) => toast(e.message, 'err'));
    } else if (S.view === 'events') {
      $('evt-type').onchange = (e) => { S.evtFilter = e.target.value; S.renderedView = null; render(false); };
      $('evt-q').oninput = (e) => { S.evtSearch = e.target.value; S.renderedView = null; render(false); $('evt-q').focus(); const l = $('evt-q').value.length; $('evt-q').setSelectionRange(l, l); };
    } else if (S.view === 'settings') {
      $('set-form').onsubmit = (e) => {
        e.preventDefault();
        const net = { mode: $('s-wmode').value, sta_ssid: $('s-ssid').value.trim(), mdns_host: $('s-mdns').value.trim() };
        if ($('s-pass').value) net.sta_pass = $('s-pass').value;
        withBtnBusy($('s-save-btn'), 'Saving...', () => api('/api/settings', {
          method: 'PUT',
          json: {
            device_name: $('s-name').value.trim(), network: net,
            sensor: { ema_alpha: parseFloat($('s-alpha').value), deadband_g: parseFloat($('s-dead').value), simulation_mode: $('s-sim').checked, weight_sensor_enabled: !$('s-weight-off').checked },
            lighting: { default_brightness: parseInt($('s-bright').value, 10), timeout_s: parseInt($('s-ltime').value, 10) },
            camera: { external_cv_enabled: $('s-extcv').checked, external_cv_url: $('s-cvurl').value.trim(), live_stream_mode: $('s-streammode') ? $('s-streammode').value : 'balanced' }
          }
        }).then(() => {
          if ($('s-streammode')) S.fastStream = $('s-streammode').value === 'high_speed';
          toast('Changes saved', 'ok'); loadViewData(true);
        }).catch((err) => toast(err.message, 'err')));
      };
      $('bk-down').onclick = () => api('/api/backup').then((b) => {
        const a = document.createElement('a');
        a.href = URL.createObjectURL(new Blob([JSON.stringify(b, null, 2)], { type: 'application/json' }));
        a.download = 'dargy-backup.json'; a.click();
        toast('Backup downloaded', 'ok');
      }).catch((e) => toast(e.message, 'err'));
      $('bk-file').onchange = (e) => {
        const f = e.target.files[0]; if (!f) return;
        f.text().then((txt) => api('/api/restore', { method: 'POST', json: JSON.parse(txt) }))
          .then(() => { toast('Backup restored', 'ok'); loadViewData(true); }).catch((err) => toast(err.message, 'err'));
      };
      const bindDropzone = (dropId, inputId, titleId, subId, defaultTitle) => {
        const dz = $(dropId), inp = $(inputId), tEl = $(titleId), sEl = $(subId);
        if (!dz || !inp) return;
        const updateLabel = (file) => {
          if (file) {
            dz.classList.add('has-file');
            if (tEl) tEl.textContent = file.name;
            if (sEl) sEl.textContent = `${(file.size / 1024).toFixed(1)} KB ready to upload`;
          } else {
            dz.classList.remove('has-file');
            if (tEl) tEl.textContent = defaultTitle;
            if (sEl) sEl.textContent = 'or click to browse (.bin)';
          }
        };
        inp.addEventListener('change', () => updateLabel(inp.files && inp.files[0]));
        ['dragenter', 'dragover'].forEach((ev) => dz.addEventListener(ev, (e) => {
          e.preventDefault(); e.stopPropagation(); dz.classList.add('is-dragover');
        }));
        ['dragleave', 'drop'].forEach((ev) => dz.addEventListener(ev, (e) => {
          e.preventDefault(); e.stopPropagation(); dz.classList.remove('is-dragover');
        }));
        dz.addEventListener('drop', (e) => {
          const files = e.dataTransfer && e.dataTransfer.files;
          if (!files || !files.length) return;
          const file = files[0];
          if (!file.name.toLowerCase().endsWith('.bin')) {
            toast('Please drop a compiled .bin firmware file', 'err');
            return;
          }
          try {
            const dt = new DataTransfer();
            dt.items.add(file);
            inp.files = dt.files;
          } catch (_) {}
          updateLabel(file);
        });
      };
      bindDropzone('ota-main-drop', 'ota-main-file', 'ota-main-drop-title', 'ota-main-drop-sub', 'Drop main_controller.ino.bin here');
      bindDropzone('ota-cam-drop', 'ota-cam-file', 'ota-cam-drop-title', 'ota-cam-drop-sub', 'Drop camera_controller.ino.bin here');

      const startOta = async (target) => {
        const isMain = target === 'main';
        const fileEl = $(isMain ? 'ota-main-file' : 'ota-cam-file');
        const stateEl = $(isMain ? 'ota-main-state' : 'ota-cam-state');
        const progEl = $(isMain ? 'ota-main-prog' : 'ota-cam-prog');
        const barEl = $(isMain ? 'ota-main-bar' : 'ota-cam-bar');
        const btnMain = $('ota-main-btn'), btnCam = $('ota-cam-btn');
        const f = fileEl && fileEl.files ? fileEl.files[0] : null;
        if (!f) { toast('Select a compiled .bin firmware file first', 'err'); return; }
        const head = new Uint8Array(await f.slice(0, 1).arrayBuffer());
        if (!head.length || head[0] !== 0xE9) {
          toast('Invalid ESP32 binary (missing 0xE9 header)', 'err');
          return;
        }
        const fd = new FormData();
        fd.append('firmware', f, f.name);
        const camIp = !isMain && $('ota-cam-ip') ? $('ota-cam-ip').value.trim() : '';
        if (camIp) fd.append('cam_ip', camIp);

        S.otaBusy = true;
        if (btnMain) btnMain.disabled = true;
        if (btnCam) btnCam.disabled = true;
        progEl.classList.remove('hidden', 'ok');
        progEl.classList.add('is-active');
        setBarProgress(barEl, 0);
        stateEl.textContent = 'Uploading 0%...';

        const xhr = new XMLHttpRequest();
        xhr.open('POST', isMain ? '/api/ota/main' : '/api/ota/camera', true);
        xhr.setRequestHeader('X-Firmware-Size', String(f.size));
        if (S.pin) xhr.setRequestHeader('Authorization', 'Bearer ' + S.pin);
        if (camIp) xhr.setRequestHeader('X-Target-IP', camIp);
        xhr.upload.onprogress = (ev) => {
          if (ev.lengthComputable) {
            const pct = Math.min(100, Math.round((ev.loaded / ev.total) * 100));
            setBarProgress(barEl, pct);
            stateEl.textContent = pct < 100 ? ('Uploading ' + pct + '%...') : 'Flashing & verifying...';
          }
        };
        const finish = (msg, kind) => {
          S.otaBusy = false;
          progEl.classList.remove('is-active');
          if (btnMain) btnMain.disabled = false;
          if (btnCam) btnCam.disabled = false;
          if (stateEl) stateEl.textContent = msg;
          if (kind) toast(msg, kind);
        };
        xhr.onerror = () => finish('Network error during upload', 'err');
        xhr.onload = () => {
          let data = null;
          try { data = JSON.parse(xhr.responseText || '{}'); } catch (_) {}
          if (xhr.status === 401) { promptPin(); finish('Authorization required', 'err'); return; }
          if (xhr.status !== 200 || (data && data.ok === false)) {
            const msg = (data && data.error && data.error.message) || ('HTTP ' + xhr.status);
            finish(msg, 'err');
            return;
          }
          setBarProgress(barEl, 100);
          progEl.classList.add('ok');
          stateEl.textContent = 'Rebooting device...';
          let tries = 0;
          const poll = setInterval(async () => {
            tries++;
            try {
              const res = await fetch(isMain ? '/api/health' : '/api/camera/status', { cache: 'no-store' });
              const j = await res.json();
              if (res.ok && j.ok && (isMain || (j.online && tries >= 2))) {
                clearInterval(poll);
                finish((isMain ? 'Main ESP32' : 'ESP32-CAM') + ' updated (v' + (j.firmware_version || '?') + ')', 'ok');
                loadViewData(true);
                return;
              }
            } catch (_) {}
            if (tries >= 18) {
              clearInterval(poll);
              finish('Uploaded; waiting for device to reconnect', 'info');
            }
          }, 1500);
        };
        xhr.send(fd);
      };
      if ($('ota-main-btn')) $('ota-main-btn').onclick = () => startOta('main');
      if ($('ota-cam-btn')) $('ota-cam-btn').onclick = () => startOta('camera');

      let jobPoll = null;
      const setOtaBtnsDisabled = (disabled) => {
        ['ota-main-btn', 'ota-cam-btn', 'ota-auto-both', 'ota-auto-main', 'ota-auto-cam'].forEach((id) => {
          if ($(id)) $(id).disabled = disabled;
        });
      };
      const renderOtaJob = (job) => {
        const msgEl = $('ota-job-msg'), progEl = $('ota-job-prog'), barEl = $('ota-job-bar'), logEl = $('ota-job-log');
        if (!job || !msgEl) return;
        const pctMap = { idle: 0, building: 35, uploading_camera: 68, uploading_main: 88, done: 100, failed: 100 };
        msgEl.textContent = job.message || job.error || 'Ready.';
        if (job.stage && job.stage !== 'idle') {
          progEl.classList.remove('hidden');
          progEl.classList.toggle('is-active', !!job.running);
          progEl.classList.toggle('ok', job.stage === 'done');
          progEl.classList.toggle('warn', job.stage === 'failed');
          setBarProgress(barEl, pctMap[job.stage] || 15);
        }
        if (job.log_tail) {
          logEl.classList.remove('hidden');
          logEl.textContent = job.log_tail;
        }
        S.otaBusy = !!job.running;
        setOtaBtnsDisabled(S.otaBusy);
      };
      const pollOtaJob = () => {
        if (jobPoll) return;
        jobPoll = setInterval(async () => {
          if (S.view !== 'settings') { clearInterval(jobPoll); jobPoll = null; return; }
          try {
            const res = await api('/api/ota/job');
            const job = res.job || {};
            renderOtaJob(job);
            if (!job.running) {
              clearInterval(jobPoll);
              jobPoll = null;
              if (job.stage === 'done') {
                toast(job.message || 'Firmware updated', 'ok');
                setTimeout(() => { if (S.view === 'settings') loadViewData(true); }, 3500);
              } else if (job.stage === 'failed') {
                toast(job.error || 'Build/update failed', 'err');
              }
            }
          } catch (_) {}
        }, 1500);
      };
      const startAutoBuild = (target) => {
        const camIp = $('ota-cam-ip') ? $('ota-cam-ip').value.trim() : '';
        S.otaBusy = true;
        setOtaBtnsDisabled(true);
        api('/api/ota/build-and-update', { method: 'POST', json: { target, cam_ip: camIp } })
          .then((r) => { renderOtaJob(r.job); pollOtaJob(); })
          .catch((e) => {
            S.otaBusy = false;
            setOtaBtnsDisabled(false);
            if ($('ota-job-msg')) $('ota-job-msg').textContent = e.message;
            toast(e.message, 'err');
          });
      };
      if ($('ota-auto-both')) {
        $('ota-auto-both').onclick = () => startAutoBuild('both');
        $('ota-auto-main').onclick = () => startAutoBuild('main');
        $('ota-auto-cam').onclick = () => startAutoBuild('camera');
        api('/api/ota/job').then((r) => {
          if (r.job && r.job.stage !== 'idle') {
            renderOtaJob(r.job);
            if (r.job.running) pollOtaJob();
          }
        }).catch(() => {});
      }
    }
  }

  function openItemModal(item) {
    const scaleWt = S.dash ? S.dash.summary.measured_weight_g : 0;
    openModal(item ? 'Edit item' : 'Add item', `
      <form id="it-form">
        <div class="field"><label for="it-name">Item name</label><input id="it-name" required value="${esc(item ? item.name : '')}"></div>
        <div class="field"><label for="it-cat">Category</label><select id="it-cat">${['Electronics', 'Stationery', 'Tools', 'Miscellaneous', 'Unknown'].map((c) => `<option ${item && item.category === c ? 'selected' : ''}>${c}</option>`).join('')}</select></div>
        <div class="grid">
          <div class="field"><label for="it-qty">Quantity</label><input type="number" id="it-qty" min="0" value="${item ? item.quantity : 1}"></div>
          <div class="field"><label for="it-uw">Unit weight (g)</label><input type="number" step="0.01" id="it-uw" min="0" value="${item ? item.unit_weight_g : 0}"></div>
        </div>
        ${scaleWt > 0.5 ? `<button class="btn-ghost btn-sm" type="button" id="it-learn" style="margin-bottom:.75rem">Calculate unit weight from scale (${scaleWt.toFixed(1)} g / qty)</button>` : ''}
        <div class="field"><label for="it-min">Low-stock alert threshold</label><input type="number" id="it-min" min="0" value="${item ? item.min_threshold : 0}"></div>
        <div class="field"><label for="it-desc">Notes</label><input id="it-desc" value="${esc(item ? item.description : '')}"></div>
        <label style="display:block;margin-bottom:.8rem"><input type="checkbox" id="it-act" checked> Assign as active drawer item</label>
        <button class="btn btn-sm" type="submit">${item ? 'Save changes' : 'Add item'}</button>
      </form>`, () => {
      if ($('it-learn')) $('it-learn').onclick = () => {
        const q = Math.max(1, parseInt($('it-qty').value, 10) || 1);
        $('it-uw').value = (scaleWt / q).toFixed(3);
      };
      $('it-form').onsubmit = (e) => {
        e.preventDefault();
        const payload = {
          name: $('it-name').value.trim(), category: $('it-cat').value,
          quantity: parseInt($('it-qty').value, 10) || 0,
          unit_weight_g: parseFloat($('it-uw').value) || 0,
          min_threshold: parseInt($('it-min').value, 10) || 0,
          description: $('it-desc').value.trim(), assign_active: $('it-act').checked
        };
        const req = item ? api('/api/inventory/' + item.id, { method: 'PUT', json: payload }) : api('/api/inventory', { method: 'POST', json: payload });
        req.then(() => { closeModal(); toast(item ? 'Changes saved' : 'Item added', 'ok'); loadViewData(true); }).catch((err) => toast(err.message, 'err'));
      };
    });
  }

  function openVerifyItemModal(item) {
    openModal('Verify count', `
      <form id="vf-form">
        <div class="field"><label for="vf-qty">Confirmed count for ${esc(item.name)}</label><input type="number" id="vf-qty" min="0" value="${item.quantity}"></div>
        <button class="btn btn-sm" type="submit">Verify count</button>
      </form>`, () => {
      $('vf-form').onsubmit = (e) => {
        e.preventDefault();
        api(`/api/inventory/${item.id}/verify`, { method: 'POST', json: { quantity: parseInt($('vf-qty').value, 10) } })
          .then(() => { closeModal(); toast('Count verified', 'ok'); loadViewData(true); }).catch((err) => toast(err.message, 'err'));
      };
    });
  }

  function openRefUploadModal(item) {
    openModal('Upload reference photo', `
      <p class="small">Resized in your browser to fit ESP32 flash storage (&le; 25 KB JPEG).</p>
      <input type="file" id="ref-file" accept="image/*">
      <button class="btn btn-sm" id="ref-send" type="button" style="margin-top:.8rem">Upload photo</button>`, () => {
      $('ref-send').onclick = async () => {
        const f = $('ref-file').files[0]; if (!f) return;
        const img = new Image(); img.src = URL.createObjectURL(f);
        await new Promise((res) => { img.onload = res; });
        const c = document.createElement('canvas');
        const sc = Math.min(1, 240 / Math.max(img.width, img.height));
        c.width = Math.round(img.width * sc); c.height = Math.round(img.height * sc);
        c.getContext('2d').drawImage(img, 0, 0, c.width, c.height);
        const blob = await new Promise((res) => c.toBlob(res, 'image/jpeg', 0.72));
        if (blob.size > 25000) { toast('Compressed photo still exceeds 25 KB', 'err'); return; }
        api(`/api/inventory/${item.id}/reference`, { method: 'POST', headers: { 'Content-Type': 'image/jpeg' }, body: await blob.arrayBuffer() })
          .then(() => { closeModal(); toast('Photo uploaded', 'ok'); loadViewData(true); }).catch((e) => toast(e.message, 'err'));
      };
    });
  }

  function render(forceRebuild = true) {
    const [t, sub] = TITLES[S.view] || ['Dargy', ''];
    const titleEl = $('page-title');
    if (titleEl.textContent !== t) {
      titleEl.textContent = t;
      $('page-subtitle').textContent = sub;
      restartClass(titleEl, 'swap');
      restartClass($('page-subtitle'), 'swap');
    } else {
      $('page-subtitle').textContent = sub;
    }

    if (S.dash) {
      $('sim-banner').classList.toggle('hidden', !S.dash.simulation_mode);
      const hubB = $('hub-badge');
      if (hubB) {
        hubB.classList.toggle('hidden', !S.dash.hub_mode);
        if (S.dash.hub_mode) {
          hubB.textContent = 'Hub: ' + (S.dash.storage_engine === 'sqlite' ? 'SQLite' : 'Active');
          hubB.classList.add('badge-info');
        }
      }
      const prevBadgeEsp = S.prev.tbEsp;
      const espOnline = !!(S.dash.system && S.dash.system.esp32_online);
      S.prev.tbEsp = espOnline;
      const espB = $('esp-badge');
      espB.textContent = espOnline ? 'ESP32: Online' : 'ESP32: Offline';
      espB.classList.remove('badge-info');
      espB.classList.toggle('badge-ok', espOnline);
      espB.classList.toggle('badge-err', !espOnline);
      if (prevBadgeEsp !== undefined && prevBadgeEsp !== espOnline) restartClass(espB, 'state-snap');
      const prevBadgeDoor = S.prev.tbDoor;
      S.prev.tbDoor = S.dash.drawer.open;
      const drB = $('drawer-badge');
      drB.textContent = S.dash.drawer.open ? 'Drawer: Open' : 'Drawer: Closed';
      drB.classList.toggle('badge-warn', !!S.dash.drawer.open);
      drB.classList.toggle('badge-ok', !S.dash.drawer.open);
      if (prevBadgeDoor !== undefined && prevBadgeDoor !== S.dash.drawer.open) restartClass(drB, 'state-snap');
      const prevBadgeCam = S.prev.tbCam;
      S.prev.tbCam = S.dash.camera.online;
      const camB = $('cam-badge');
      camB.textContent = S.dash.camera.online ? 'Camera: Online' : 'Camera: Offline';
      camB.classList.toggle('badge-ok', !!S.dash.camera.online);
      camB.classList.toggle('badge-err', !S.dash.camera.online);
      if (prevBadgeCam !== undefined && prevBadgeCam !== S.dash.camera.online) restartClass(camB, 'state-snap');

      const nv = S.dash.summary.needs_verification_count || 0;
      const prevNv = S.prev.verifyCount;
      S.prev.verifyCount = nv;
      const pill = $('verify-nav-badge');
      pill.textContent = nv;
      pill.classList.toggle('hidden', nv === 0);
      if (prevNv !== undefined && prevNv !== nv && nv > 0) restartClass(pill, 'bump');
    }

    const vc = $('view-container');
    const playEnter = (isFirst) => {
      if (reducedMotion()) return;
      vc.classList.remove('enter-fwd', 'enter-bwd', 'boot');
      if (isFirst) {
        vc.classList.add('boot');
        setTimeout(() => vc.classList.remove('boot'), 560);
      } else {
        const cls = (S.navDir || 1) >= 0 ? 'enter-fwd' : 'enter-bwd';
        requestAnimationFrame(() => vc.classList.add(cls));
      }
    };

    if (S.view === 'overview') {
      if (S.renderedView !== 'overview') {
        vc.innerHTML = renderOverviewShell();
        S.renderedView = 'overview';
        bindDynamicHandlers();
        const isFirst = !S.booted;
        S.booted = true;
        playEnter(isFirst);
      }
      patchOverview();
      return;
    }

    if (S.view === 'sensors' && !forceRebuild && S.renderedView === 'sensors') {
      patchSensorsLive();
      return;
    }

    if (!forceRebuild && (S.view === 'inventory' || S.view === 'events' || S.view === 'settings') && S.renderedView === S.view) {
      return;
    }

    if (!forceRebuild && S.view === 'camera' && S.renderedView === 'camera') {
      const c = S.cam || {};
      const recsSig = (S.recs || []).map((r) => `${r.id}:${r.status}:${r.verified_by_user ? 1 : 0}`).join(',');
      const sig = `${c.online}|${c.latest_capture_id}|${c.latest_capture_ts}|${c.last_error || ''}|${recsSig}`;
      if (sig === S.prev.camSig) return;
      S.prev.camSig = sig;
    }

    if (!forceRebuild && S.view === 'drawer' && S.renderedView === 'drawer') {
      const dr = S.drawer || {};
      const sig = `${dr.open}|${fmtG(dr.measured_weight_g, 1)}|${fmtG(dr.empty_container_g, 1)}|${dr.led_on}|${dr.led_brightness}|${dr.last_capture_id}|${dr.estimated_item_count}`;
      if (sig === S.prev.drSig) return;
      S.prev.drSig = sig;
    }

    if (S.view === 'camera' && S.cam) {
      const c = S.cam;
      const recsSig = (S.recs || []).map((r) => `${r.id}:${r.status}:${r.verified_by_user ? 1 : 0}`).join(',');
      S.prev.camSig = `${c.online}|${c.latest_capture_id}|${c.latest_capture_ts}|${c.last_error || ''}|${recsSig}`;
    }
    if (S.view === 'drawer' && S.drawer) {
      const dr = S.drawer;
      S.prev.drSig = `${dr.open}|${fmtG(dr.measured_weight_g, 1)}|${fmtG(dr.empty_container_g, 1)}|${dr.led_on}|${dr.led_brightness}|${dr.last_capture_id}|${dr.estimated_item_count}`;
    }

    if (S.view !== 'sensors' && _chartRO) { _chartRO.disconnect(); _chartRO = null; }

    let html = '';
    if (S.view === 'drawer') html = renderDrawerHtml();
    else if (S.view === 'inventory') html = renderInventoryHtml();
    else if (S.view === 'camera') html = renderCameraHtml();
    else if (S.view === 'sensors') html = renderSensorsHtml();
    else if (S.view === 'events') html = renderEventsHtml();
    else if (S.view === 'settings') html = renderSettingsHtml();
    vc.innerHTML = html;
    S.renderedView = S.view;
    if (forceRebuild) playEnter(!S.booted);
    S.booted = true;
    bindDynamicHandlers();
  }

  async function loadViewData(force = false) {
    try {
      const promises = [api('/api/dashboard')];
      if (S.view === 'overview') promises.push(api('/api/inventory'));
      else if (S.view === 'drawer') promises.push(api('/api/drawers/drawer-1'));
      else if (S.view === 'inventory') promises.push(api('/api/inventory'));
      else if (S.view === 'camera') promises.push(api('/api/camera/status'), api('/api/recognition/history'), api('/api/inventory'));
      else if (S.view === 'sensors') promises.push(api('/api/drawers/drawer-1'), api('/api/drawers/drawer-1/weight'));
      else if (S.view === 'events') promises.push(api('/api/events'));
      else if (S.view === 'settings') promises.push(api('/api/settings'), api('/api/diagnostics'), api('/api/health'), api('/api/camera/status'));

      const res = await Promise.all(promises);
      S.dash = res[0];
      if (S.view === 'overview') S.items = res[1].items;
      else if (S.view === 'drawer') S.drawer = res[1];
      else if (S.view === 'inventory') S.items = res[1].items;
      else if (S.view === 'camera') { S.cam = res[1]; S.recs = res[2].history; S.items = res[3].items; }
      else if (S.view === 'sensors') { S.drawer = res[1]; S.weights = res[2]; }
      else if (S.view === 'events') S.events = res[1].events;
      else if (S.view === 'settings') { S.settings = res[1].settings; S.diag = res[2]; S.health = res[3]; S.cam = res[4]; }

      setConn(true, S.ws && S.ws.readyState === 1 ? 'Live (WebSocket)' : 'Connected (HTTP)');
      render(force || S.renderedView !== S.view);
    } catch (_) {
      setConn(false, 'Disconnected');
    }
  }

  function switchView(view) {
    if (view === S.view && S.renderedView === view) { setSidebarOpen(false); return; }
    const fromIdx = VIEW_ORDER.indexOf(S.view);
    const toIdx = VIEW_ORDER.indexOf(view);
    S.navDir = toIdx >= fromIdx ? 1 : -1;
    S.view = view;
    S.renderedView = null;
    document.querySelectorAll('.nav-btn').forEach((b) => b.classList.toggle('active', b.dataset.view === view));
    setNavIndicator(false);
    setSidebarOpen(false);
    if (window.scrollY > 40) window.scrollTo({ top: 0, behavior: reducedMotion() ? 'auto' : 'smooth' });
    loadViewData(true);
  }

  document.addEventListener('keydown', (e) => {
    if (e.metaKey || e.ctrlKey || e.altKey) return;
    const tag = (e.target && e.target.tagName) || '';
    if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT' || (e.target && e.target.isContentEditable)) return;
    const idx = parseInt(e.key, 10) - 1;
    if (idx >= 0 && idx < VIEW_ORDER.length) switchView(VIEW_ORDER[idx]);
  });

  function connectWs(port) {
    try {
      const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
      const ws = new WebSocket(proto + location.hostname + ':' + (port || 81) + '/ws');
      S.ws = ws;
      ws.onopen = () => setConn(true, 'Live (WebSocket)', true);
      ws.onmessage = () => {
        restartClass($('conn-dot'), 'ping');
        if (S.view === 'overview' || S.view === 'sensors' || S.view === 'drawer') loadViewData(false);
      };
      ws.onclose = () => {
        if (S.connected) setConn(true, 'Polling (HTTP)');
        setTimeout(() => connectWs(port), 5000);
      };
    } catch (_) {}
  }

  $('nav-links').onclick = (e) => {
    const btn = e.target.closest('.nav-btn');
    if (btn && btn.dataset.view) switchView(btn.dataset.view);
  };
  $('sim-jump-btn').onclick = () => switchView('sensors');
  $('menu-toggle').onclick = () => setSidebarOpen(!$('sidebar').classList.contains('open'));
  if ($('sidebar-scrim')) $('sidebar-scrim').onclick = () => setSidebarOpen(false);
  $('pin-btn').onclick = promptPin;
  $('theme-toggle').onclick = () => {
    const html = document.documentElement;
    const next = html.dataset.theme === 'dark' ? 'light' : 'dark';
    if (!reducedMotion()) {
      html.classList.add('theme-animating');
      setTimeout(() => html.classList.remove('theme-animating'), 260);
    }
    html.dataset.theme = next;
    localStorage.setItem('sb_theme', next);
    $('theme-toggle').textContent = next === 'dark' ? 'Light theme' : 'Dark theme';
    if (S.view === 'sensors') drawWeightChart();
  };

  window.addEventListener('resize', () => setNavIndicator(true));
  requestAnimationFrame(() => setNavIndicator(true));

  const savedTheme = localStorage.getItem('sb_theme');
  if (savedTheme) {
    document.documentElement.dataset.theme = savedTheme;
    $('theme-toggle').textContent = savedTheme === 'dark' ? 'Light theme' : 'Dark theme';
  }

  loadViewData(true).then(() => {
    connectWs(S.dash ? S.dash.ws_port : 81);
    setInterval(() => loadViewData(false), 3000);
  });
})();
