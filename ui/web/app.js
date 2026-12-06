(() => {
  const params = new URLSearchParams(window.location.search);
  const TOKEN = params.get('token') || '';
  const i18n = window.StratumI18n;
  const t = (key, vars) => i18n.t(key, vars);

  // Zero-PII local ring buffer of uncaught UI JS errors (attached ONLY if user sends manual bug report with diagnostics)
  const recentJsErrors = [];
  function pushJsError(msg) {
    const clean = String(msg || '').replace(/[\r\n]+/g, ' ').trim().slice(0, 220);
    if (!clean) return;
    if (recentJsErrors[recentJsErrors.length - 1] === clean) return;
    recentJsErrors.push(clean);
    if (recentJsErrors.length > 5) recentJsErrors.shift();
  }
  window.addEventListener('error', (ev) => {
    const loc = ev.filename ? `${ev.filename.split('/').pop()}:${ev.lineno || 0}` : 'ui';
    pushJsError(`[${loc}] ${ev.message || 'Script error'}`);
  });
  window.addEventListener('unhandledrejection', (ev) => {
    const r = ev.reason;
    pushJsError(`[promise] ${(r && r.message) ? r.message : String(r || 'unhandled rejection')}`);
  });

  const state = {
    profiles: [],
    allProfiles: [],
    activeStorage: null,
    engines: [],
    enginesMeta: null,
    highlightEngineId: null,
    activeProfileId: 'heavy-335',
    cfgSubTab: 'overlay',
    cfgList: [],
    cfgFilter: 'all',
    cfgSearch: '',
    cfgActiveFile: null,
    cfgActiveData: null,
    cfgRawMode: false,
    fomodRecords: [],
    fomodWizard: null,
    mode: 'architect',
    view: 'architect',
    archSubTab: 'mods',     // mods | plugins
    loadOrderData: null,
    modPluginBadges: {},
    pluginFilter: 'all',    // all | active | full | esl | off
    layerData: null,
    lastTelemetry: null,
    filterMode: 'all',      // all | conflicts | f4se
    activeSlice: null,      // overrides | f4se | scripts | textures | plugins | null
    search: '',
    selectedModIdx: null,
    settingsOpen: false,
    forkModalOpen: false,
    gamePickerOpen: false,
    gamePickerFilter: 'all',
    gamePickerSearch: '',
    forkTab: 'mount',
    cleanTestMode: false,
    settings: {
      language: 'ru',
      defaultMode: 'architect',
      uiDensity: 'standard',
      animations: 'cinematic',
      glowIntensity: 'high',
      vfsCopyOnWrite: true,
      vfsNativeRoot: true,
      vfsWaitTree: true,
      vfsQuiet: true,
      vfsDiagnosticTrace: true,
      packThreads: 0,
      packHardlink: true,
      packCodec: 'xpress_huff',
      packPreLaunchVerify: false,
      casCacheDir: ''
    },
    systemInfo: {
      cpuThreads: 12,
      stratumVersion: '0.4.0-monolith'
    }
  };

  async function api(url, opts = {}) {
    const headers = Object.assign({ 'X-Stratum-Token': TOKEN }, opts.headers || {});
    if (opts.body && !headers['Content-Type']) headers['Content-Type'] = 'application/json';
    const res = await fetch(url, Object.assign({}, opts, { headers }));
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    return res.json();
  }

  let toastTimer = null;
  function showToast(msg) {
    const el = document.getElementById('toast');
    el.textContent = msg;
    el.classList.remove('hidden');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => el.classList.add('hidden'), 3200);
  }

  function formatNumber(n) {
    try {
      return Number(n).toLocaleString(i18n.currentCode || 'ru');
    } catch (_) {
      return String(n);
    }
  }

  function formatBytes(b) {
    if (!b || b <= 0) return '0 B';
    if (b >= 1024 * 1024 * 1024) return (b / (1024 * 1024 * 1024)).toFixed(2) + ' GB';
    if (b >= 1024 * 1024) return (b / (1024 * 1024)).toFixed(1) + ' MB';
    if (b >= 1024) return (b / 1024).toFixed(0) + ' KB';
    return b + ' B';
  }

  function formatUptime(sec) {
    const m = String(Math.floor(sec / 60)).padStart(2, '0');
    const s = String(sec % 60).padStart(2, '0');
    return `${m}:${s}`;
  }

  // ---- APPLY VISUAL PREFERENCES ----
  function applyVisualPreferences() {
    const s = state.settings;
    document.body.classList.toggle('density-compact', s.uiDensity === 'compact');
    document.body.classList.toggle('motion-reduced', s.animations === 'reduced');
    document.body.classList.remove('glow-balanced', 'glow-subtle');
    if (s.glowIntensity === 'balanced') document.body.classList.add('glow-balanced');
    if (s.glowIntensity === 'subtle') document.body.classList.add('glow-subtle');

    const meta = i18n.getMeta();
    const pill = document.getElementById('topLangPill');
    if (pill) pill.textContent = meta.badge || meta.code.toUpperCase();
  }

  // ---- NATIVE FRAMELESS WINDOW CONTROLS & DRAG ----
  document.getElementById('winMin').onclick   = () => api('/api/window/minimize', { method: 'POST' }).catch(() => {});
  document.getElementById('winMax').onclick   = () => api('/api/window/maximize', { method: 'POST' }).catch(() => {});
  document.getElementById('winClose').onclick = () => api('/api/window/close', { method: 'POST' }).catch(() => {});
  document.getElementById('topbar').addEventListener('mousedown', (e) => {
    if (e.button === 0 && !e.target.closest('button, input')) {
      api('/api/window/drag', { method: 'POST' }).catch(() => {});
    }
  });
  document.getElementById('topbar').addEventListener('dblclick', (e) => {
    if (!e.target.closest('button, input')) api('/api/window/maximize', { method: 'POST' }).catch(() => {});
  });

  // ---- 3D BOTTOM-REAR EMERGING SETTINGS MONOLITH ----
  function openSettings(initialTab = null) {
    state.settingsOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const stage = document.getElementById('settingsStage');
    stage.classList.add('open');
    stage.setAttribute('aria-hidden', 'false');
    if (initialTab) {
      document.querySelectorAll('.stab-btn').forEach(b => b.classList.toggle('active', b.dataset.stab === initialTab));
      document.querySelectorAll('.spane').forEach(p => p.classList.toggle('active', p.id === `spane-${initialTab}`));
    }
    refreshSettingsFromServer().catch(() => {});
    if (typeof loadStorageDrives === 'function') loadStorageDrives().catch(() => {});
  }

  function closeSettings() {
    state.settingsOpen = false;
    document.getElementById('monolithShell').classList.remove('settings-open');
    const stage = document.getElementById('settingsStage');
    stage.classList.remove('open');
    stage.setAttribute('aria-hidden', 'true');
  }

  function toggleSettings() {
    if (state.settingsOpen) closeSettings();
    else openSettings();
  }

  const topSetBtn = document.getElementById('topSettingsBtn');
  if (topSetBtn) topSetBtn.onclick = toggleSettings;
  const railSetBtn = document.getElementById('railSettingsBtn');
  if (railSetBtn) railSetBtn.onclick = toggleSettings;
  const navSetBtn = document.getElementById('navSettingsBtn');
  if (navSetBtn) navSetBtn.onclick = openSettings;
  document.getElementById('settingsCloseBtn').onclick = closeSettings;
  document.getElementById('settingsDoneBtn').onclick  = closeSettings;
  document.getElementById('settingsBackdrop').onclick = closeSettings;
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') {
      if (pendingDelProfile) closeDeleteProfileModal();
      else if (state.stratumListModalOpen) closeStratumListModal();
      else if (state.smartSortModalOpen) closeSmartSortModal();
      else if (state.forgeModalOpen) closeForgeModal();
      else if (state.tweakModalOpen) closeTweakModal();
      else if (state.patcherModalOpen) closePatcherModal();
      else if (state.toolsModalOpen) closeToolsModal();
      else if (state.gamePickerOpen) closeGamePicker();
      else if (state.forkModalOpen) closeForkModal();
      else if (state.settingsOpen) closeSettings();
    }
  });

  // ---- 3D EMERGING USER FORK MODAL ("ANTI-RULE-11") ----
  function openForkModal() {
    if (state.settingsOpen) closeSettings();
    if (state.toolsModalOpen) closeToolsModal();
    state.forkModalOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('forkStage');
    st.classList.add('open');
    st.setAttribute('aria-hidden', 'false');
  }
  function closeForkModal() {
    state.forkModalOpen = false;
    if (!state.settingsOpen && !state.toolsModalOpen) document.getElementById('monolithShell').classList.remove('settings-open');
    const st = document.getElementById('forkStage');
    st.classList.remove('open');
    st.setAttribute('aria-hidden', 'true');
  }

  document.getElementById('btnOpenForkModal').onclick = openForkModal;
  document.getElementById('playerAddForkBtn').onclick = openForkModal;
  document.getElementById('forkCloseBtn').onclick     = closeForkModal;
  document.getElementById('forkCancelBtn').onclick    = closeForkModal;
  document.getElementById('forkBackdrop').onclick     = closeForkModal;

  // ---- V1.3.0: 3D EMERGING EXTERNAL VFS TOOLS MODAL + LOAD ORDER AUTO-SORT ----
  async function loadVfsTools() {
    const listEl = document.getElementById('vfsToolsList');
    if (!listEl) return;
    listEl.innerHTML = `<div class="loading-state">${escHtml(t('tools.modal.scanning'))}</div>`;
    try {
      const r = await api(`/api/tools?profileId=${encodeURIComponent(state.activeProfileId || '')}`);
      const tools = (r && r.ok && Array.isArray(r.tools)) ? r.tools : [];
      if (!tools.length) {
        listEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('tools.modal.empty'))}</div>`;
        return;
      }
      listEl.innerHTML = tools.map(tool => {
        const autoTag = tool.autoDetected ? `<span class="vfs-tool-cat auto">${escHtml(t('tools.badge.auto'))}</span>` : '';
        const catTag  = tool.category ? `<span class="vfs-tool-cat">${escHtml(tool.category)}</span>` : '';
        const delBtn  = !tool.autoDetected
          ? `<button class="action-btn ghost small vfs-tool-del" data-tool-id="${escHtml(tool.id)}" title="${escHtml(t('tools.btn.remove'))}">✕</button>`
          : '';
        return `
          <div class="vfs-tool-row">
            <div class="vfs-tool-info">
              <div class="vfs-tool-head">
                <span class="vfs-tool-name">${escHtml(tool.name)}</span>
                ${catTag}${autoTag}
              </div>
              <div class="vfs-tool-path" title="${escHtml(tool.exePath)}">${escHtml(tool.exePath)}${tool.args ? '  ' + escHtml(tool.args) : ''}</div>
            </div>
            <div class="vfs-tool-actions">
              <button class="action-btn emerald small vfs-tool-run" data-tool-id="${escHtml(tool.id)}" data-tool-name="${escHtml(tool.name)}">${escHtml(t('tools.btn.run'))}</button>
              ${delBtn}
            </div>
          </div>`;
      }).join('');

      listEl.querySelectorAll('.vfs-tool-run').forEach(btn => {
        btn.onclick = async () => {
          btn.disabled = true;
          const toolId = btn.dataset.toolId;
          const toolName = btn.dataset.toolName || 'Tool';
          try {
            const res = await api('/api/tools/launch', {
              method: 'POST',
              body: JSON.stringify({ profileId: state.activeProfileId, toolId })
            });
            if (res && res.ok) {
              showToast(t('tools.toast.launched', { name: res.toolName || toolName }));
              closeToolsModal();
            } else if (res && res.error === 'already_running') {
              showToast(t('tools.toast.busy'));
            } else {
              showToast(t('tools.toast.launchFail', { err: (res && res.error) || 'error' }));
            }
          } catch (_) {
            showToast(t('tools.toast.launchFail', { err: 'network' }));
          } finally {
            btn.disabled = false;
          }
        };
      });

      listEl.querySelectorAll('.vfs-tool-del').forEach(btn => {
        btn.onclick = async () => {
          const id = btn.dataset.toolId;
          const res = await api('/api/tools/remove', {
            method: 'POST',
            body: JSON.stringify({ profileId: state.activeProfileId, id })
          });
          if (res && res.ok) {
            showToast(t('tools.toast.removed'));
            loadVfsTools();
          }
        };
      });
    } catch (_) {
      listEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('tools.modal.empty'))}</div>`;
    }
  }

  // ---- V1.5.0: TOOL HUB (OFFICIAL GITHUB RELEASES AUTO-INSTALLER & AUTO-BINDER) ----
  async function loadToolHub() {
    const gridEl  = document.getElementById('vfsToolHubList');
    const badgeEl = document.getElementById('toolHubEngineBadge');
    if (!gridEl) return;
    gridEl.innerHTML = `<div class="loading-state">${escHtml(t('toolhub.loading'))}</div>`;
    try {
      const r = await api(`/api/toolhub/catalog?profileId=${encodeURIComponent(state.activeProfileId || '')}`);
      const isRu = (i18n && i18n.currentCode === 'ru');
      if (badgeEl && r && r.ok) {
        badgeEl.textContent = `${(r.engineId || 'ALL').toUpperCase()} • ${(r.archetype || 'GENERIC').toUpperCase()}`;
      }
      const items = (r && r.ok && Array.isArray(r.tools)) ? r.tools : [];
      if (!items.length) {
        gridEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('toolhub.empty'))}</div>`;
        return;
      }
      gridEl.innerHTML = items.map(it => {
        const desc = isRu ? (it.descRu || it.descEn || '') : (it.descEn || it.descRu || '');
        const modeTag = it.installMode === 'mod_layer' ? 'VFS LAYER' : 'VFS EXE';
        const verTag  = it.installed ? `<span class="toolhub-ver-pill">✓ ${escHtml(it.installedVersion || 'OK')}</span>` : '';
        const btnLbl  = it.installed ? t('toolhub.btn.reinstall') : t('toolhub.btn.install');
        const btnCls  = it.installed ? 'ghost' : 'emerald';
        return `
          <div class="toolhub-card ${it.installed ? 'installed' : ''}">
            <div class="toolhub-card-top">
              <strong class="toolhub-card-name">${escHtml(it.name)}</strong>
              <span class="vfs-tool-cat">${escHtml(modeTag)}</span>
              ${verTag}
            </div>
            <div class="toolhub-card-desc">${escHtml(desc)}</div>
            <div class="toolhub-card-foot">
              <span class="toolhub-repo">${escHtml(it.githubRepo || '')}</span>
              <button class="action-btn ${btnCls} small toolhub-install-btn" data-hub-id="${escHtml(it.id)}" data-hub-name="${escHtml(it.name)}" data-hub-mode="${escHtml(it.installMode || 'tool_exe')}">${escHtml(btnLbl)}</button>
            </div>
          </div>`;
      }).join('');

      gridEl.querySelectorAll('.toolhub-install-btn').forEach(btn => {
        btn.onclick = async () => {
          const toolId   = btn.dataset.hubId;
          const toolName = btn.dataset.hubName || toolId;
          const mode     = btn.dataset.hubMode || 'tool_exe';
          const prevTxt  = btn.textContent;
          btn.disabled = true;
          btn.textContent = t('toolhub.btn.installing');
          try {
            const res = await api('/api/toolhub/install', {
              method: 'POST',
              body: JSON.stringify({ profileId: state.activeProfileId, toolId })
            });
            if (res && res.ok) {
              showToast(t('toolhub.toast.installed', { name: res.name || toolName, ver: res.version || 'latest' }));
              await loadVfsTools();
              await loadToolHub();
              if (mode === 'mod_layer') await loadLayers(false, { skipSidePanels: true });
            } else {
              showToast(t('toolhub.toast.fail', { err: (res && res.error) || 'error' }));
              btn.textContent = prevTxt;
              btn.disabled = false;
            }
          } catch (e) {
            showToast(t('toolhub.toast.fail', { err: (e && e.message) || 'network' }));
            btn.textContent = prevTxt;
            btn.disabled = false;
          }
        };
      });
    } catch (_) {
      gridEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('toolhub.empty'))}</div>`;
    }
  }

  function openToolsModal() {
    if (state.settingsOpen) closeSettings();
    if (state.forkModalOpen) closeForkModal();
    if (state.forgeModalOpen) closeForgeModal();
    if (state.smartSortModalOpen) closeSmartSortModal();
    if (state.stratumListModalOpen) closeStratumListModal();
    state.toolsModalOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('toolsStage');
    if (st) {
      st.classList.add('open');
      st.setAttribute('aria-hidden', 'false');
    }
    loadVfsTools();
    loadToolHub();
  }
  function closeToolsModal() {
    state.toolsModalOpen = false;
    if (!state.settingsOpen && !state.forkModalOpen && !state.tweakModalOpen && !state.patcherModalOpen && !state.forgeModalOpen && !state.smartSortModalOpen && !state.stratumListModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('toolsStage');
    if (st) {
      st.classList.remove('open');
      st.setAttribute('aria-hidden', 'true');
    }
  }

  const btnArchTools = document.getElementById('archToolsBtn');
  if (btnArchTools) btnArchTools.onclick = openToolsModal;
  const btnToolsClose = document.getElementById('toolsCloseBtn');
  if (btnToolsClose) btnToolsClose.onclick = closeToolsModal;
  const btnToolsDone = document.getElementById('toolsDoneBtn');
  if (btnToolsDone) btnToolsDone.onclick = closeToolsModal;
  const toolsBg = document.getElementById('toolsBackdrop');
  if (toolsBg) toolsBg.onclick = closeToolsModal;
  const btnToolsRefresh = document.getElementById('toolsRefreshBtn');
  if (btnToolsRefresh) btnToolsRefresh.onclick = () => { loadVfsTools(); loadToolHub(); };

  const btnToolBrowse = document.getElementById('toolBrowseBtn');
  if (btnToolBrowse) {
    btnToolBrowse.onclick = async () => {
      const r = await api('/api/tools/browse', { method: 'POST', body: '{}' });
      if (r && r.ok && r.path) {
        const pEl = document.getElementById('toolPathInput');
        const nEl = document.getElementById('toolNameInput');
        if (pEl) pEl.value = r.path;
        if (nEl && !nEl.value.trim() && r.name) nEl.value = r.name;
      }
    };
  }
  const btnToolAdd = document.getElementById('toolAddBtn');
  if (btnToolAdd) {
    btnToolAdd.onclick = async () => {
      const pEl = document.getElementById('toolPathInput');
      const nEl = document.getElementById('toolNameInput');
      const aEl = document.getElementById('toolArgsInput');
      const exePath = pEl ? pEl.value.trim() : '';
      if (!exePath) { showToast(t('tools.toast.invalidExe')); return; }
      const r = await api('/api/tools/add', {
        method: 'POST',
        body: JSON.stringify({
          profileId: state.activeProfileId,
          exePath,
          name: nEl ? nEl.value.trim() : '',
          args: aEl ? aEl.value.trim() : ''
        })
      });
      if (r && r.ok) {
        if (pEl) pEl.value = '';
        if (nEl) nEl.value = '';
        if (aEl) aEl.value = '';
        showToast(t('tools.toast.added', { name: r.name || 'Tool' }));
        loadVfsTools();
      } else {
        showToast(t('tools.toast.invalidExe'));
      }
    };
  }

  const btnArchAutoSort = document.getElementById('archAutoSortBtn');
  if (btnArchAutoSort) {
    btnArchAutoSort.onclick = () => {
      if (!state.activeProfileId) return;
      openSmartSortModal();
    };
  }

  // ---- V1.4.0: STRATUM TWEAK STUDIO (BUILT-IN UNIVERSAL BETHINI FOR ALL ENGINES) ----
  let tweakSchemaCache = null;
  let tweakDraftValues = {};

  function renderTweakStudioBody() {
    const preEl = document.getElementById('tweakPresetsGrid');
    const lstEl = document.getElementById('tweakControlsList');
    if (!tweakSchemaCache || !preEl || !lstEl) return;
    const isRu = (i18n && i18n.currentCode === 'ru');

    const titleEl = document.getElementById('tweakTitle');
    const subEl   = document.getElementById('tweakSubtitle');
    const eyeEl   = document.getElementById('tweakEyebrow');
    const footEl  = document.getElementById('tweakFooterMeta');
    if (titleEl) titleEl.textContent = isRu ? (tweakSchemaCache.titleRu || tweakSchemaCache.titleEn) : tweakSchemaCache.titleEn;
    if (subEl)   subEl.textContent   = isRu ? (tweakSchemaCache.subtitleRu || tweakSchemaCache.subtitleEn) : tweakSchemaCache.subtitleEn;
    if (eyeEl)   eyeEl.textContent   = `STRATUM TWEAK STUDIO • ${(tweakSchemaCache.archetype || 'generic').toUpperCase()}`;
    if (footEl)  footEl.textContent  = `${tweakSchemaCache.schemaName || 'generic'}.json • ${tweakSchemaCache.hasBackups ? t('tweak.footer.backupReady') : t('tweak.footer.clean')}`;

    const presets = Array.isArray(tweakSchemaCache.presets) ? tweakSchemaCache.presets : [];
    preEl.innerHTML = presets.map(p => `
      <button type="button" class="tweak-preset-card" data-preset-id="${escHtml(p.id)}">
        <div class="tweak-preset-name">${escHtml(isRu ? (p.nameRu || p.nameEn) : p.nameEn)}</div>
        <div class="tweak-preset-desc">${escHtml(isRu ? (p.descRu || p.descEn) : p.descEn)}</div>
      </button>`).join('');

    preEl.querySelectorAll('.tweak-preset-card').forEach(card => {
      card.onclick = () => {
        const pid = card.dataset.presetId;
        const p = presets.find(x => x.id === pid);
        if (!p || !p.values) return;
        Object.entries(p.values).forEach(([k, v]) => { tweakDraftValues[k] = String(v); });
        preEl.querySelectorAll('.tweak-preset-card').forEach(c => c.classList.toggle('active', c === card));
        renderTweakControlsOnly();
        showToast(t('tweak.toast.presetLoaded', { name: isRu ? (p.nameRu || p.nameEn) : p.nameEn }));
      };
    });

    renderTweakControlsOnly();
  }

  function renderTweakControlsOnly() {
    const lstEl = document.getElementById('tweakControlsList');
    if (!tweakSchemaCache || !lstEl) return;
    const isRu = (i18n && i18n.currentCode === 'ru');
    const ctrls = Array.isArray(tweakSchemaCache.controls) ? tweakSchemaCache.controls : [];
    const byCat = new Map();
    ctrls.forEach(c => {
      const cat = c.category || 'General';
      if (!byCat.has(cat)) byCat.set(cat, []);
      byCat.get(cat).push(c);
    });

    const parts = [];
    for (const [cat, items] of byCat.entries()) {
      parts.push(`<div class="tweak-cat-head">${escHtml(cat)}</div>`);
      for (const c of items) {
        const cur = (c.id in tweakDraftValues) ? tweakDraftValues[c.id] : String(c.currentVal ?? c.defaultVal ?? '');
        const isMod = String(cur).toLowerCase() !== String(c.defaultVal ?? '').toLowerCase();
        const lbl = isRu ? (c.labelRu || c.labelEn) : c.labelEn;
        const dsc = isRu ? (c.descRu || c.descEn) : c.descEn;
        let inputHtml = '';
        if (c.type === 'toggle') {
          const onV = String(c.onVal ?? '1');
          const checked = String(cur).toLowerCase() === onV.toLowerCase();
          inputHtml = `<label class="srow toggle-row" style="margin:0;padding:0;background:none;border:none">
            <input type="checkbox" class="stoggle tweak-input" data-ctrl-id="${escHtml(c.id)}" data-on="${escHtml(onV)}" data-off="${escHtml(String(c.offVal ?? '0'))}" ${checked ? 'checked' : ''} />
            <span class="stoggle-track"></span>
          </label>`;
        } else if (c.type === 'select' && Array.isArray(c.options)) {
          const optsHtml = c.options.map(o => {
            const ov = String(o.value ?? '');
            const ol = isRu ? (o.labelRu || o.labelEn) : o.labelEn;
            const sel = ov.toLowerCase() === String(cur).toLowerCase() ? 'selected' : '';
            return `<option value="${escHtml(ov)}" ${sel}>${escHtml(ol)}</option>`;
          }).join('');
          inputHtml = `<select class="tweak-input" data-ctrl-id="${escHtml(c.id)}">${optsHtml}</select>`;
        } else if (c.type === 'range') {
          inputHtml = `<input type="range" class="tweak-input" data-ctrl-id="${escHtml(c.id)}" min="${c.min ?? 0}" max="${c.max ?? 100}" step="${c.step ?? 1}" value="${escHtml(cur)}" />
            <span class="tweak-range-val" id="twVal_${escHtml(c.id)}">${escHtml(cur)}</span>`;
        } else {
          inputHtml = `<input type="text" class="search-input tweak-input" style="width:140px" data-ctrl-id="${escHtml(c.id)}" value="${escHtml(cur)}" />`;
        }
        parts.push(`
          <div class="tweak-ctrl-row ${isMod ? 'modified' : ''}">
            <div class="tweak-ctrl-info">
              <div class="tweak-ctrl-label">${escHtml(lbl)}</div>
              <div class="tweak-ctrl-desc">${escHtml(dsc)}</div>
            </div>
            <div class="tweak-ctrl-input">${inputHtml}</div>
          </div>`);
      }
    }
    lstEl.innerHTML = parts.join('');
    lstEl.querySelectorAll('.tweak-input').forEach(el => {
      el.addEventListener('input', () => {
        const id = el.dataset.ctrlId;
        if (el.type === 'checkbox') {
          tweakDraftValues[id] = el.checked ? el.dataset.on : el.dataset.off;
        } else {
          tweakDraftValues[id] = el.value;
          const vEl = document.getElementById('twVal_' + id);
          if (vEl) vEl.textContent = el.value;
        }
      });
      el.addEventListener('change', () => {
        const id = el.dataset.ctrlId;
        tweakDraftValues[id] = (el.type === 'checkbox') ? (el.checked ? el.dataset.on : el.dataset.off) : el.value;
      });
    });
  }

  async function loadTweakStudio() {
    const lstEl = document.getElementById('tweakControlsList');
    if (lstEl) lstEl.innerHTML = `<div class="loading-state">${escHtml(t('tweak.modal.loading'))}</div>`;
    try {
      const r = await api(`/api/tweaks/schema?profileId=${encodeURIComponent(state.activeProfileId || '')}`);
      if (r && r.ok) {
        tweakSchemaCache = r;
        tweakDraftValues = {};
        (r.controls || []).forEach(c => { tweakDraftValues[c.id] = String(c.currentVal ?? c.defaultVal ?? ''); });
        renderTweakStudioBody();
      }
    } catch (_) {
      if (lstEl) lstEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('tweak.toast.fail'))}</div>`;
    }
  }

  function openTweakModal() {
    if (state.settingsOpen) closeSettings();
    if (state.forkModalOpen) closeForkModal();
    if (state.toolsModalOpen) closeToolsModal();
    if (state.patcherModalOpen) closePatcherModal();
    state.tweakModalOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('tweakStage');
    if (st) { st.classList.add('open'); st.setAttribute('aria-hidden', 'false'); }
    loadTweakStudio();
  }
  function closeTweakModal() {
    state.tweakModalOpen = false;
    if (!state.settingsOpen && !state.forkModalOpen && !state.toolsModalOpen && !state.patcherModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('tweakStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
  }

  const btnArchTweak = document.getElementById('archTweakStudioBtn');
  if (btnArchTweak) btnArchTweak.onclick = openTweakModal;
  const btnTweakClose = document.getElementById('tweakCloseBtn');
  if (btnTweakClose) btnTweakClose.onclick = closeTweakModal;
  const btnTweakCancel = document.getElementById('tweakCancelBtn');
  if (btnTweakCancel) btnTweakCancel.onclick = closeTweakModal;
  const tweakBg = document.getElementById('tweakBackdrop');
  if (tweakBg) tweakBg.onclick = closeTweakModal;

  const btnTweakApply = document.getElementById('tweakApplyBtn');
  if (btnTweakApply) {
    btnTweakApply.onclick = async () => {
      btnTweakApply.disabled = true;
      try {
        const r = await api('/api/tweaks/apply', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, values: tweakDraftValues })
        });
        if (r && r.ok) {
          showToast(t('tweak.toast.applied', { keys: r.appliedKeys || 0, files: r.filesModified || 0 }));
          await loadTweakStudio();
        } else {
          showToast(t('tweak.toast.fail'));
        }
      } catch (_) {
        showToast(t('tweak.toast.fail'));
      } finally {
        btnTweakApply.disabled = false;
      }
    };
  }
  const btnTweakRevert = document.getElementById('tweakRevertBtn');
  if (btnTweakRevert) {
    btnTweakRevert.onclick = async () => {
      btnTweakRevert.disabled = true;
      try {
        const r = await api('/api/tweaks/revert', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId })
        });
        if (r && r.ok) {
          showToast(t('tweak.toast.reverted', { files: r.filesRestored || 0 }));
          await loadTweakStudio();
        }
      } finally {
        btnTweakRevert.disabled = false;
      }
    };
  }

  // ---- V1.4.0: STRATUM NATIVE CONFLICT PATCHER MODAL (UNIVERSAL 3-WAY + TES4 ESP-FE) ----
  function renderPatcherReport(rep) {
    const kpiEl  = document.getElementById('patcherKpiStrip');
    const listEl = document.getElementById('patcherItemsList');
    const footEl = document.getElementById('patcherFooterMeta');
    const revBtn = document.getElementById('patcherRevertBtn');
    if (!kpiEl || !listEl || !rep) return;

    kpiEl.innerHTML = `
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('patcher.kpi.textFiles'))}</div><div class="patcher-kpi-num">${rep.textFilesMerged || 0}</div></div>
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('patcher.kpi.textKeys'))}</div><div class="patcher-kpi-num">${rep.textKeysRescued || 0}</div></div>
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('patcher.kpi.tes4Recs'))}</div><div class="patcher-kpi-num">${rep.tes4RecordsMerged || 0}</div></div>
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('patcher.kpi.tes4Entries'))}</div><div class="patcher-kpi-num">${rep.tes4EntriesRescued || 0}</div></div>`;

    if (footEl) {
      footEl.textContent = `${(rep.archetype || 'generic').toUpperCase()} • ${rep.patchActive ? t('patcher.status.active') : t('patcher.status.inactive')}`;
    }
    if (revBtn) revBtn.disabled = !rep.patchActive;

    const items = Array.isArray(rep.items) ? rep.items : [];
    if (!items.length) {
      listEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('patcher.modal.empty'))}</div>`;
      return;
    }
    listEl.innerHTML = items.slice(0, 120).map(it => `
      <div class="patcher-item-row">
        <div class="patcher-item-top">
          <span class="patcher-item-target">${escHtml(it.target)}</span>
          <span class="vfs-tool-cat auto">${escHtml((it.kind || '').toUpperCase())}</span>
        </div>
        <div class="patcher-item-meta">${escHtml(it.detail || '')} — ${(it.sources || []).map(escHtml).join(' + ')}</div>
      </div>`).join('');
  }

  async function analyzeConflictPatch() {
    const listEl = document.getElementById('patcherItemsList');
    if (listEl) listEl.innerHTML = `<div class="loading-state">${escHtml(t('patcher.modal.scanning'))}</div>`;
    try {
      const r = await api(`/api/patcher/analyze?profileId=${encodeURIComponent(state.activeProfileId || '')}`);
      if (r && r.ok) renderPatcherReport(r);
    } catch (_) {
      if (listEl) listEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('patcher.toast.fail'))}</div>`;
    }
  }

  function openPatcherModal() {
    if (state.settingsOpen) closeSettings();
    if (state.forkModalOpen) closeForkModal();
    if (state.toolsModalOpen) closeToolsModal();
    if (state.tweakModalOpen) closeTweakModal();
    state.patcherModalOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('patcherStage');
    if (st) { st.classList.add('open'); st.setAttribute('aria-hidden', 'false'); }
    analyzeConflictPatch();
  }
  function closePatcherModal() {
    state.patcherModalOpen = false;
    if (!state.settingsOpen && !state.forkModalOpen && !state.toolsModalOpen && !state.tweakModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('patcherStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
  }

  const btnArchPatcher = document.getElementById('archPatcherBtn');
  if (btnArchPatcher) btnArchPatcher.onclick = openPatcherModal;
  const btnPatcherClose = document.getElementById('patcherCloseBtn');
  if (btnPatcherClose) btnPatcherClose.onclick = closePatcherModal;
  const patcherBg = document.getElementById('patcherBackdrop');
  if (patcherBg) patcherBg.onclick = closePatcherModal;
  const btnPatcherRescan = document.getElementById('patcherRescanBtn');
  if (btnPatcherRescan) btnPatcherRescan.onclick = analyzeConflictPatch;

  const btnPatcherBuild = document.getElementById('patcherBuildBtn');
  if (btnPatcherBuild) {
    btnPatcherBuild.onclick = async () => {
      btnPatcherBuild.disabled = true;
      try {
        const r = await api('/api/patcher/build', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId })
        });
        if (r && r.ok) {
          renderPatcherReport(r);
          showToast(t('patcher.toast.built', {
            files: r.textFilesMerged || 0,
            recs: r.tes4RecordsMerged || 0,
            rescued: (r.textKeysRescued || 0) + (r.tes4EntriesRescued || 0)
          }));
          await loadLayers(false, { skipSidePanels: true });
        } else {
          showToast(t('patcher.toast.fail'));
        }
      } catch (_) {
        showToast(t('patcher.toast.fail'));
      } finally {
        btnPatcherBuild.disabled = false;
      }
    };
  }
  const btnPatcherRevert = document.getElementById('patcherRevertBtn');
  if (btnPatcherRevert) {
    btnPatcherRevert.onclick = async () => {
      btnPatcherRevert.disabled = true;
      try {
        const r = await api('/api/patcher/revert', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId })
        });
        if (r && r.ok) {
          showToast(t('patcher.toast.reverted'));
          await analyzeConflictPatch();
          await loadLayers(false, { skipSidePanels: true });
        }
      } finally {
        btnPatcherRevert.disabled = false;
      }
    };
  }

  // ---- V1.5.0: MODPACK FORGE WIZARD ("+ NEW MODPACK" FOR HUMANS) ----
  let forgeEnginesList = [];
  let forgeSelectedEngine = null;

  function renderForgeGamesGrid() {
    const gridEl = document.getElementById('forgeGamesGrid');
    if (!gridEl) return;
    const q = (document.getElementById('forgeGameSearch')?.value || '').trim().toLowerCase();
    const list = forgeEnginesList.filter(g => {
      if (!q) return true;
      return (g.displayName || '').toLowerCase().includes(q)
        || (g.engineId || '').toLowerCase().includes(q)
        || (g.archetype || '').toLowerCase().includes(q)
        || (g.engineFamily || '').toLowerCase().includes(q);
    });
    if (!list.length) {
      gridEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('forge.emptySearch'))}</div>`;
      return;
    }
    gridEl.innerHTML = list.map(g => {
      const sel = forgeSelectedEngine && forgeSelectedEngine.engineId === g.engineId;
      const badge = g.detected
        ? `<span class="forge-det-pill ok">✓ PC</span>`
        : `<span class="forge-det-pill">${escHtml((g.archetype || 'game').toUpperCase())}</span>`;
      return `
        <button type="button" class="forge-game-card ${sel ? 'selected' : ''} ${g.detected ? 'detected' : ''}" data-eng-id="${escHtml(g.engineId)}">
          <div class="forge-game-top">
            <strong>${escHtml(g.displayName)}</strong>
            ${badge}
          </div>
          <div class="forge-game-sub">${escHtml(g.engineFamily || g.archetype || '')}</div>
        </button>`;
    }).join('');

    gridEl.querySelectorAll('.forge-game-card').forEach(btn => {
      btn.onclick = () => {
        const eid = btn.dataset.engId;
        const g = forgeEnginesList.find(x => x.engineId === eid);
        if (!g) return;
        forgeSelectedEngine = g;
        const dirEl = document.getElementById('forgeGameDir');
        const metaEl = document.getElementById('forgeSelectedMeta');
        const nameEl = document.getElementById('forgePackName');
        if (dirEl && g.installDir) dirEl.value = g.installDir;
        else if (dirEl && !g.detected) dirEl.value = '';
        if (nameEl && !nameEl.value.trim()) nameEl.value = `${g.shortTag || g.displayName} Custom Pack`;
        if (metaEl) metaEl.textContent = `${g.displayName} • ${(g.archetype || 'generic').toUpperCase()} • ${g.detected ? 'Detected' : 'Manual path'}`;
        renderForgeGamesGrid();
      };
    });
  }

  async function openForgeModal() {
    if (state.settingsOpen) closeSettings();
    if (state.forkModalOpen) closeForkModal();
    if (state.toolsModalOpen) closeToolsModal();
    if (state.tweakModalOpen) closeTweakModal();
    if (state.patcherModalOpen) closePatcherModal();
    if (state.smartSortModalOpen) closeSmartSortModal();
    if (state.stratumListModalOpen) closeStratumListModal();
    state.forgeModalOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('forgeStage');
    if (st) { st.classList.add('open'); st.setAttribute('aria-hidden', 'false'); }

    const gridEl = document.getElementById('forgeGamesGrid');
    if (gridEl && !forgeEnginesList.length) {
      gridEl.innerHTML = `<div class="loading-state">${escHtml(t('toolhub.loading'))}</div>`;
    }
    try {
      const r = await api('/api/engines');
      const raw = (r && Array.isArray(r.engines)) ? r.engines : (Array.isArray(state.engines) ? state.engines : []);
      forgeEnginesList = raw.slice().sort((a, b) => {
        if (Boolean(b.detected) !== Boolean(a.detected)) return b.detected ? 1 : -1;
        return String(a.displayName || '').localeCompare(String(b.displayName || ''));
      });
      if (!forgeSelectedEngine && forgeEnginesList.length) {
        forgeSelectedEngine = forgeEnginesList[0];
        const dirEl = document.getElementById('forgeGameDir');
        if (dirEl && forgeSelectedEngine.installDir && !dirEl.value) dirEl.value = forgeSelectedEngine.installDir;
      }
      renderForgeGamesGrid();
    } catch (_) {
      if (gridEl) gridEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('forge.emptySearch'))}</div>`;
    }
  }
  function closeForgeModal() {
    state.forgeModalOpen = false;
    if (!state.settingsOpen && !state.forkModalOpen && !state.toolsModalOpen && !state.tweakModalOpen && !state.patcherModalOpen && !state.smartSortModalOpen && !state.stratumListModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('forgeStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
  }

  const btnForgeOpen = document.getElementById('forgeNewPackBtn');
  if (btnForgeOpen) btnForgeOpen.onclick = openForgeModal;
  const btnForgeClose = document.getElementById('forgeCloseBtn');
  if (btnForgeClose) btnForgeClose.onclick = closeForgeModal;
  const btnForgeCancel = document.getElementById('forgeCancelBtn');
  if (btnForgeCancel) btnForgeCancel.onclick = closeForgeModal;
  const forgeBg = document.getElementById('forgeBackdrop');
  if (forgeBg) forgeBg.onclick = closeForgeModal;
  const forgeSearchEl = document.getElementById('forgeGameSearch');
  if (forgeSearchEl) forgeSearchEl.addEventListener('input', renderForgeGamesGrid);

  const btnForgeCreate = document.getElementById('forgeCreateBtn');
  if (btnForgeCreate) {
    btnForgeCreate.onclick = async () => {
      if (!forgeSelectedEngine) { showToast(t('forge.toast.pickGame')); return; }
      const packName = (document.getElementById('forgePackName')?.value || '').trim();
      const gameDir  = (document.getElementById('forgeGameDir')?.value || '').trim();
      const applyRec = Boolean(document.getElementById('forgeApplyTweaks')?.checked);
      if (!packName || !gameDir) { showToast(t('forge.toast.fillFields')); return; }
      btnForgeCreate.disabled = true;
      try {
        const r = await api('/api/forge/create', {
          method: 'POST',
          body: JSON.stringify({
            engineId: forgeSelectedEngine.engineId,
            packName,
            gameDir,
            applyRecommendedTweaks: applyRec
          })
        });
        if (r && r.ok && r.profileId) {
          closeForgeModal();
          await loadProfiles(r.profileId);
          switchView('architect');
          showToast(t('forge.toast.created', { name: r.displayName || packName, tweaks: r.tweaksApplied || 0 }));
        } else {
          showToast(t('forge.toast.fail', { err: (r && r.error) || 'error' }));
        }
      } catch (e) {
        showToast(t('forge.toast.fail', { err: (e && e.message) || 'error' }));
      } finally {
        btnForgeCreate.disabled = false;
      }
    };
  }

  // ---- V1.5.0: STRATUM SMART SORTER v2 MODAL (FORMID GRAPH + LOCK PINS + DRY-RUN) ----
  let smartSortLastReport = null;

  function renderSmartSortReport(rep) {
    smartSortLastReport = rep;
    const kpiEl  = document.getElementById('smartSortKpiStrip');
    const listEl = document.getElementById('smartSortMovesList');
    const footEl = document.getElementById('smartSortFooterMeta');
    const appBtn = document.getElementById('smartSortApplyBtn');
    if (!kpiEl || !listEl || !rep) return;

    const isRu = (i18n && i18n.currentCode === 'ru');
    kpiEl.innerHTML = `
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('smartsort.kpi.total'))}</div><div class="patcher-kpi-num">${rep.totalItems || 0}</div></div>
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('smartsort.kpi.moves'))}</div><div class="patcher-kpi-num">${rep.movedCount || 0}</div></div>
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('smartsort.kpi.locked'))}</div><div class="patcher-kpi-num">${rep.lockedCount || 0}</div></div>
      <div class="patcher-kpi-box"><div class="patcher-kpi-lbl">${escHtml(t('smartsort.kpi.conflicts'))}</div><div class="patcher-kpi-num">${rep.conflictsAnalyzed || 0}</div></div>`;

    if (footEl) {
      footEl.textContent = `${(rep.engineMode || 'universal').toUpperCase()} • ${rep.formIdEdgesAdded || 0} edges • Minimal-Move`;
    }
    if (appBtn) appBtn.disabled = !(rep.movedCount > 0);

    const miss = Array.isArray(rep.missingMasters) ? rep.missingMasters : [];
    const moves = Array.isArray(rep.moves) ? rep.moves : [];
    const parts = [];
    if (miss.length > 0) {
      parts.push(`<div class="smartsort-warn-banner">⚠ ${escHtml(t('smartsort.missingMasters', { count: miss.length }))}: ${miss.slice(0, 6).map(escHtml).join(', ')}</div>`);
    }
    if (!moves.length) {
      parts.push(`<div class="vfs-tools-empty">✓ ${escHtml(t('smartsort.optimal'))}</div>`);
    } else {
      parts.push(moves.slice(0, 150).map(mv => {
        const reason = isRu ? (mv.reasonRu || mv.reasonEn || '') : (mv.reasonEn || mv.reasonRu || '');
        return `
          <div class="patcher-item-row">
            <div class="patcher-item-top">
              <span class="patcher-item-target">${escHtml(mv.itemName)}</span>
              <span class="vfs-tool-cat auto">#${(mv.fromIndex ?? 0) + 1} → #${(mv.toIndex ?? 0) + 1}</span>
              <span class="vfs-tool-cat">${escHtml((mv.kind || 'rule').toUpperCase())}</span>
            </div>
            <div class="patcher-item-meta">${escHtml(reason)}</div>
          </div>`;
      }).join(''));
    }
    listEl.innerHTML = parts.join('');
  }

  async function runSmartSortPreview() {
    const listEl = document.getElementById('smartSortMovesList');
    if (listEl) listEl.innerHTML = `<div class="loading-state">${escHtml(t('smartsort.modal.analyzing'))}</div>`;
    try {
      const r = await api('/api/load-order/smart-sort', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, dryRun: true })
      });
      if (r && r.ok) renderSmartSortReport(r);
      else if (listEl) listEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('autosort.toast.fail'))}</div>`;
    } catch (_) {
      if (listEl) listEl.innerHTML = `<div class="vfs-tools-empty">${escHtml(t('autosort.toast.fail'))}</div>`;
    }
  }

  function openSmartSortModal() {
    if (state.settingsOpen) closeSettings();
    if (state.forkModalOpen) closeForkModal();
    if (state.toolsModalOpen) closeToolsModal();
    if (state.tweakModalOpen) closeTweakModal();
    if (state.patcherModalOpen) closePatcherModal();
    if (state.forgeModalOpen) closeForgeModal();
    if (state.stratumListModalOpen) closeStratumListModal();
    state.smartSortModalOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('smartSortStage');
    if (st) { st.classList.add('open'); st.setAttribute('aria-hidden', 'false'); }
    runSmartSortPreview();
  }
  function closeSmartSortModal() {
    state.smartSortModalOpen = false;
    if (!state.settingsOpen && !state.forkModalOpen && !state.toolsModalOpen && !state.tweakModalOpen && !state.patcherModalOpen && !state.forgeModalOpen && !state.stratumListModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('smartSortStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
  }

  const btnSsClose = document.getElementById('smartSortCloseBtn');
  if (btnSsClose) btnSsClose.onclick = closeSmartSortModal;
  const btnSsCancel = document.getElementById('smartSortCancelBtn');
  if (btnSsCancel) btnSsCancel.onclick = closeSmartSortModal;
  const ssBg = document.getElementById('smartSortBackdrop');
  if (ssBg) ssBg.onclick = closeSmartSortModal;
  const btnSsRepreview = document.getElementById('smartSortPreviewBtn');
  if (btnSsRepreview) btnSsRepreview.onclick = runSmartSortPreview;

  const btnSsLockAll = document.getElementById('smartSortLockAllBtn');
  if (btnSsLockAll) {
    btnSsLockAll.onclick = async () => {
      const items = (smartSortLastReport && Array.isArray(smartSortLastReport.sortedOrder)) ? smartSortLastReport.sortedOrder : [];
      if (!items.length) return;
      const r = await api('/api/load-order/locks', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, locked: items })
      });
      if (r && r.ok) {
        showToast(t('smartsort.toast.locked', { count: r.lockedCount || items.length }));
        await runSmartSortPreview();
      }
    };
  }
  const btnSsUnlockAll = document.getElementById('smartSortUnlockAllBtn');
  if (btnSsUnlockAll) {
    btnSsUnlockAll.onclick = async () => {
      const r = await api('/api/load-order/locks', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, locked: [] })
      });
      if (r && r.ok) {
        showToast(t('smartsort.toast.unlocked'));
        await runSmartSortPreview();
      }
    };
  }
  const btnSsApply = document.getElementById('smartSortApplyBtn');
  if (btnSsApply) {
    btnSsApply.onclick = async () => {
      btnSsApply.disabled = true;
      try {
        const r = await api('/api/load-order/smart-sort', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, dryRun: false })
        });
        if (r && r.ok) {
          renderSmartSortReport(r);
          showToast(t('smartsort.toast.applied', { moved: r.movedCount || 0 }));
          await loadLayers(false, { skipSidePanels: true });
        } else {
          showToast(t('autosort.toast.fail'));
        }
      } catch (_) {
        showToast(t('autosort.toast.fail'));
      } finally {
        btnSsApply.disabled = false;
      }
    };
  }

  // ---- V1.5.0: NATIVE .STRATUMLIST MODPACK STUDIO (ZERO-DMCA EXPORT & ANTI-R11 INSTALL) ----
  function switchSlistTab(which) {
    const tExp = document.getElementById('slistTabExport');
    const tIns = document.getElementById('slistTabInstall');
    const pExp = document.getElementById('slistPaneExport');
    const pIns = document.getElementById('slistPaneInstall');
    if (tExp) tExp.classList.toggle('active', which === 'export');
    if (tIns) tIns.classList.toggle('active', which === 'install');
    if (pExp) pExp.classList.toggle('active', which === 'export');
    if (pIns) pIns.classList.toggle('active', which === 'install');
  }

  function openStratumListModal() {
    if (state.settingsOpen) closeSettings();
    if (state.forkModalOpen) closeForkModal();
    if (state.toolsModalOpen) closeToolsModal();
    if (state.tweakModalOpen) closeTweakModal();
    if (state.patcherModalOpen) closePatcherModal();
    if (state.forgeModalOpen) closeForgeModal();
    if (state.smartSortModalOpen) closeSmartSortModal();
    state.stratumListModalOpen = true;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('stratumListStage');
    if (st) { st.classList.add('open'); st.setAttribute('aria-hidden', 'false'); }

    const activeProf = (state.allProfiles || []).find(p => p.id === state.activeProfileId);
    const nameEl = document.getElementById('slistPackName');
    const dirEl  = document.getElementById('slistTargetGameDir');
    if (nameEl && activeProf && !nameEl.value) nameEl.value = activeProf.displayName || activeProf.name || 'MyModpack';
    if (dirEl && activeProf && activeProf.gameDir && !dirEl.value) dirEl.value = activeProf.gameDir;
  }
  function closeStratumListModal() {
    state.stratumListModalOpen = false;
    if (!state.settingsOpen && !state.forkModalOpen && !state.toolsModalOpen && !state.tweakModalOpen && !state.patcherModalOpen && !state.forgeModalOpen && !state.smartSortModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('stratumListStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
  }

  const btnSlistOpen = document.getElementById('archStratumListBtn');
  if (btnSlistOpen) btnSlistOpen.onclick = openStratumListModal;
  const btnSlistClose = document.getElementById('stratumListCloseBtn');
  if (btnSlistClose) btnSlistClose.onclick = closeStratumListModal;
  const btnSlistDone = document.getElementById('stratumListDoneBtn');
  if (btnSlistDone) btnSlistDone.onclick = closeStratumListModal;
  const slistBg = document.getElementById('stratumListBackdrop');
  if (slistBg) slistBg.onclick = closeStratumListModal;
  const btnSlistTabExp = document.getElementById('slistTabExport');
  if (btnSlistTabExp) btnSlistTabExp.onclick = () => switchSlistTab('export');
  const btnSlistTabIns = document.getElementById('slistTabInstall');
  if (btnSlistTabIns) btnSlistTabIns.onclick = () => switchSlistTab('install');

  const btnSlistCompile = document.getElementById('slistCompileBtn');
  if (btnSlistCompile) {
    btnSlistCompile.onclick = async () => {
      const resEl = document.getElementById('slistExportResult');
      btnSlistCompile.disabled = true;
      try {
        const r = await api('/api/stratumlist/compile', {
          method: 'POST',
          body: JSON.stringify({
            profileId: state.activeProfileId,
            packName: (document.getElementById('slistPackName')?.value || '').trim(),
            version: (document.getElementById('slistPackVer')?.value || '1.0.0').trim(),
            author: (document.getElementById('slistPackAuthor')?.value || 'Author').trim(),
            description: (document.getElementById('slistPackDesc')?.value || '').trim()
          })
        });
        if (r && r.ok) {
          if (resEl) {
            resEl.innerHTML = `<div class="slist-ok-card">
              <strong>✓ ${escHtml(t('slist.res.compiled'))}</strong>
              <div><code>${escHtml(r.outPath)}</code> (${formatBytes(r.outputBytes || 0)})</div>
              <div>SHA-256: <code>${escHtml((r.manifestSha256 || '').slice(0, 24))}…</code> • Mods: ${r.modsExported || 0} • Archives: ${r.archivesMatched || 0} • Patches: ${r.inlineFilesEmbedded || 0} • Locks: ${r.lockedPluginsCount || 0}</div>
            </div>`;
          }
          showToast(t('slist.toast.compiled', { mods: r.modsExported || 0 }));
        } else {
          showToast(t('slist.toast.fail', { err: (r && r.error) || 'error' }));
        }
      } catch (e) {
        showToast(t('slist.toast.fail', { err: (e && e.message) || 'error' }));
      } finally {
        btnSlistCompile.disabled = false;
      }
    };
  }

  const btnSlistInspect = document.getElementById('slistInspectBtn');
  if (btnSlistInspect) {
    btnSlistInspect.onclick = async () => {
      const listPath = (document.getElementById('slistInputPath')?.value || '').trim();
      const resEl = document.getElementById('slistInstallResult');
      if (!listPath) { showToast(t('slist.toast.needPath')); return; }
      btnSlistInspect.disabled = true;
      try {
        const r = await api('/api/stratumlist/inspect', {
          method: 'POST',
          body: JSON.stringify({ listPath })
        });
        if (r && r.ok && resEl) {
          const intBadge = r.integrityOk ? '✓ SHA-256 OK' : '⚠ INTEGRITY MISMATCH';
          resEl.innerHTML = `<div class="slist-ok-card ${r.integrityOk ? '' : 'warn'}">
            <strong>${escHtml(r.name)} v${escHtml(r.version)} — ${escHtml(r.gameName || r.engineId)} (${intBadge})</strong>
            <div>Author: ${escHtml(r.author)} • Mods: ${r.totalMods || 0} • Cached: ${r.matchedInCache || 0} • Inline patches: ${r.inlinePatches || 0} • Missing: ${r.missingDownloads || 0}</div>
          </div>`;
        }
      } catch (e) {
        showToast(t('slist.toast.fail', { err: (e && e.message) || 'error' }));
      } finally {
        btnSlistInspect.disabled = false;
      }
    };
  }

  const btnSlistInstall = document.getElementById('slistInstallBtn');
  if (btnSlistInstall) {
    btnSlistInstall.onclick = async () => {
      const listPath   = (document.getElementById('slistInputPath')?.value || '').trim();
      const targetSlug = (document.getElementById('slistTargetSlug')?.value || '').trim();
      const gameDir    = (document.getElementById('slistTargetGameDir')?.value || '').trim();
      const resEl      = document.getElementById('slistInstallResult');
      if (!listPath || !gameDir) { showToast(t('slist.toast.needPath')); return; }
      btnSlistInstall.disabled = true;
      try {
        const r = await api('/api/stratumlist/install', {
          method: 'POST',
          body: JSON.stringify({ listPath, targetSlug, gameDir })
        });
        if (r && r.ok) {
          if (resEl) {
            resEl.innerHTML = `<div class="slist-ok-card">
              <strong>✓ ${escHtml(r.upgraded ? t('slist.res.upgraded') : t('slist.res.installed'))}</strong>
              <div>Mods: ${r.modsInstalled || 0} • Extracted: ${r.archivesExtracted || 0} • Patches: ${r.inlineFilesRestored || 0} • Preserved User Fork: ${r.preservedForkLayers || 0}</div>
            </div>`;
          }
          showToast(t('slist.toast.installed', { fork: r.preservedForkLayers || 0 }));
          if (r.profileId) await loadProfiles(r.profileId);
        } else {
          showToast(t('slist.toast.fail', { err: (r && r.error) || 'error' }));
        }
      } catch (e) {
        showToast(t('slist.toast.fail', { err: (e && e.message) || 'error' }));
      } finally {
        btnSlistInstall.disabled = false;
      }
    };
  }

  // ---- 3D EMERGING GAME DISPLAY & GRAPHICS MODAL ----
  let dispState = { mode: 'borderless', preset: 'high', nativeWidth: 1920, nativeHeight: 1080 };
  function syncDisplayModalControls() {
    document.querySelectorAll('#dispModeGroup .seg-btn').forEach(b => {
      b.classList.toggle('active', b.dataset.dispMode === dispState.mode);
    });
    document.querySelectorAll('#dispPresetGroup .seg-btn').forEach(b => {
      b.classList.toggle('active', b.dataset.dispPreset === dispState.preset);
    });
    const w = document.getElementById('dispWidth').value;
    const h = document.getElementById('dispHeight').value;
    const sel = document.getElementById('dispResPreset');
    const key = `${w}x${h}`;
    sel.value = Array.from(sel.options).some(o => o.value === key) ? key : 'custom';
  }
  async function openDisplayModal() {
    if (state.settingsOpen) closeSettings();
    if (state.forkModalOpen) closeForkModal();
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('displayStage');
    st.classList.add('open');
    st.setAttribute('aria-hidden', 'false');
    try {
      const d = await api(`/api/profile/display?profile=${encodeURIComponent(state.activeProfileId || '')}`);
      if (d && d.ok) {
        dispState.mode = d.mode || 'borderless';
        dispState.preset = d.preset || 'high';
        dispState.nativeWidth = Number(d.nativeWidth || 1920);
        dispState.nativeHeight = Number(d.nativeHeight || 1080);
        document.getElementById('dispWidth').value = d.width || dispState.nativeWidth;
        document.getElementById('dispHeight').value = d.height || dispState.nativeHeight;
        document.getElementById('dispNativeHint').textContent = t('display.res.native', { w: dispState.nativeWidth, h: dispState.nativeHeight });
        document.getElementById('dispFov').value = d.fov || 80;
        document.getElementById('dispFovVal').textContent = `${d.fov || 80}°`;
        document.getElementById('dispVsync').checked = d.vsync !== false;
        document.getElementById('dispLoose').checked = d.looseFilesEnabled !== false;
        const lockEl = document.getElementById('dispLockBorderless');
        if (lockEl) lockEl.checked = d.lockBorderless !== false;
        document.getElementById('dispIniFooter').textContent = (d.prefsIniPath || 'Prefs.ini').split('\\').slice(-2).join('\\');
        syncDisplayModalControls();
      }
    } catch (_) {}
  }
  function closeDisplayModal() {
    if (!state.settingsOpen && !state.forkModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('displayStage');
    st.classList.remove('open');
    st.setAttribute('aria-hidden', 'true');
  }
  async function openProfileSavesFolder() {
    try {
      const r = await api('/api/system/open-folder', {
        method: 'POST',
        body: JSON.stringify({ target: 'saves', profileId: state.activeProfileId || '' })
      });
      if (r && r.ok) {
        showToast(t('saves.toast.opened'));
      } else {
        showToast(t('saves.toast.fail'));
      }
    } catch (_) {
      showToast(t('saves.toast.fail'));
    }
  }
  const btnDispOpen = document.getElementById('playerDisplayBtn');
  if (btnDispOpen) btnDispOpen.onclick = openDisplayModal;
  const btnQuickDispOpen = document.getElementById('playerQuickDisplayBtn');
  if (btnQuickDispOpen) btnQuickDispOpen.onclick = openDisplayModal;
  const btnArchDispOpen = document.getElementById('archDisplayBtn');
  if (btnArchDispOpen) btnArchDispOpen.onclick = openDisplayModal;
  const btnQuickSaves = document.getElementById('playerQuickSavesBtn');
  if (btnQuickSaves) btnQuickSaves.onclick = openProfileSavesFolder;
  const btnArchSaves = document.getElementById('archSavesBtn');
  if (btnArchSaves) btnArchSaves.onclick = openProfileSavesFolder;
  const btnDispClose = document.getElementById('displayCloseBtn');
  if (btnDispClose) btnDispClose.onclick = closeDisplayModal;
  const btnDispCancel = document.getElementById('displayCancelBtn');
  if (btnDispCancel) btnDispCancel.onclick = closeDisplayModal;
  const dispBg = document.getElementById('displayBackdrop');
  if (dispBg) dispBg.onclick = closeDisplayModal;

  const btnOpenConfigs = document.getElementById('dispOpenConfigsBtn');
  if (btnOpenConfigs) btnOpenConfigs.onclick = async () => {
    try {
      const r = await api('/api/system/open-folder', {
        method: 'POST',
        body: JSON.stringify({ target: 'configs', profileId: state.activeProfileId || '' })
      });
      if (r && r.ok) showToast(t('display.configs.opened'));
      else showToast(t('display.configs.fail'));
    } catch (_) {
      showToast(t('display.configs.fail'));
    }
  };

  const btnSyncHostCfg = document.getElementById('dispSyncHostCfgBtn');
  if (btnSyncHostCfg) btnSyncHostCfg.onclick = async () => {
    btnSyncHostCfg.disabled = true;
    try {
      const r = await api('/api/profile/sync-host-configs', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId || '', overwriteExisting: true })
      });
      if (r && r.ok) {
        if ((r.copiedCount || 0) > 0) {
          showToast(t('display.configs.synced', { n: r.copiedCount }));
        } else {
          showToast(t('display.configs.none'));
        }
        await openDisplayModal();
      } else {
        showToast(t('display.configs.fail'));
      }
    } catch (_) {
      showToast(t('display.configs.fail'));
    } finally {
      btnSyncHostCfg.disabled = false;
    }
  };

  const selRes = document.getElementById('dispResPreset');
  if (selRes) selRes.onchange = () => {
    if (selRes.value !== 'custom') {
      const [w, h] = selRes.value.split('x');
      document.getElementById('dispWidth').value = w;
      document.getElementById('dispHeight').value = h;
    }
  };
  const btnDetect = document.getElementById('dispDetectBtn');
  if (btnDetect) btnDetect.onclick = () => {
    document.getElementById('dispWidth').value = dispState.nativeWidth;
    document.getElementById('dispHeight').value = dispState.nativeHeight;
    syncDisplayModalControls();
  };
  const btnQuickLock = document.getElementById('dispQuickLockBtn');
  if (btnQuickLock) btnQuickLock.onclick = async () => {
    dispState.mode = 'borderless';
    document.getElementById('dispWidth').value = dispState.nativeWidth;
    document.getElementById('dispHeight').value = dispState.nativeHeight;
    const lockEl = document.getElementById('dispLockBorderless');
    if (lockEl) lockEl.checked = true;
    syncDisplayModalControls();
    const payload = {
      profileId: state.activeProfileId || '',
      width: dispState.nativeWidth,
      height: dispState.nativeHeight,
      mode: 'borderless',
      preset: dispState.preset,
      fov: Number(document.getElementById('dispFov').value) || 80,
      vsync: document.getElementById('dispVsync').checked,
      looseFilesEnabled: document.getElementById('dispLoose').checked,
      lockBorderless: true
    };
    try {
      const r = await api('/api/profile/display', { method: 'POST', body: JSON.stringify(payload) });
      if (r && r.ok) {
        showToast(t('display.lock.toast', { w: r.width, h: r.height }));
        closeDisplayModal();
      } else {
        showToast(t('display.toast.fail'));
      }
    } catch (_) {
      showToast(t('display.toast.fail'));
    }
  };
  ['dispWidth', 'dispHeight'].forEach(id => {
    const el = document.getElementById(id);
    if (el) el.oninput = syncDisplayModalControls;
  });
  document.querySelectorAll('#dispModeGroup .seg-btn').forEach(b => {
    b.onclick = () => {
      dispState.mode = b.dataset.dispMode;
      const lockEl = document.getElementById('dispLockBorderless');
      if (lockEl) lockEl.checked = (dispState.mode === 'borderless');
      syncDisplayModalControls();
    };
  });
  const chkLockBord = document.getElementById('dispLockBorderless');
  if (chkLockBord) chkLockBord.onchange = () => {
    if (chkLockBord.checked) {
      dispState.mode = 'borderless';
      syncDisplayModalControls();
    }
  };
  document.querySelectorAll('#dispPresetGroup .seg-btn').forEach(b => {
    b.onclick = () => { dispState.preset = b.dataset.dispPreset; syncDisplayModalControls(); };
  });
  const fovSlider = document.getElementById('dispFov');
  if (fovSlider) fovSlider.oninput = () => {
    document.getElementById('dispFovVal').textContent = `${fovSlider.value}°`;
  };
  const btnDispSave = document.getElementById('displaySaveBtn');
  if (btnDispSave) btnDispSave.onclick = async () => {
    const lockEl = document.getElementById('dispLockBorderless');
    const wantLock = lockEl ? !!lockEl.checked : (dispState.mode === 'borderless');
    const effMode = wantLock ? 'borderless' : dispState.mode;
    const payload = {
      profileId: state.activeProfileId || '',
      width: Number(document.getElementById('dispWidth').value) || 1920,
      height: Number(document.getElementById('dispHeight').value) || 1080,
      mode: effMode,
      preset: dispState.preset,
      fov: Number(document.getElementById('dispFov').value) || 80,
      vsync: document.getElementById('dispVsync').checked,
      looseFilesEnabled: document.getElementById('dispLoose').checked,
      lockBorderless: wantLock
    };
    try {
      const r = await api('/api/profile/display', { method: 'POST', body: JSON.stringify(payload) });
      if (r && r.ok) {
        showToast(t('display.toast.saved', { w: r.width, h: r.height }));
        closeDisplayModal();
      } else {
        showToast(t('display.toast.fail'));
      }
    } catch (_) {
      showToast(t('display.toast.fail'));
    }
  };

  // ---- 1-CLICK COLLECTION AUTOPILOT BUTTON (FOMOD + BSDIFF40 + modRules + plugins.txt) ----
  const btnAuto = document.getElementById('playerAutopilotBtn');
  if (btnAuto) btnAuto.onclick = async () => {
    if (!state.activeProfileId) return;
    btnAuto.disabled = true;
    showToast(t('autopilot.toast.running'));
    try {
      const r = await api('/api/nexus/collection/apply-manifest', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId })
      });
      if (r && r.ok) {
        showToast(t('autopilot.toast.done', {
          plugins: r.pluginsEnabled || 0,
          fomods: r.fomodApplied || 0,
          patches: r.patchesApplied || 0
        }));
        await loadLayers(true);
      } else {
        showToast(t('autopilot.toast.fail'));
      }
    } catch (_) {
      showToast(t('autopilot.toast.fail'));
    } finally {
      btnAuto.disabled = false;
    }
  };

  function syncCleanTestUI() {
    const on = Boolean(state.cleanTestMode);
    const lbl = t(on ? 'fork.clean.btnOn' : 'fork.clean.btnOff');
    ['btnCleanTestMode', 'playerCleanTestBtn'].forEach(id => {
      const b = document.getElementById(id);
      if (b) {
        b.classList.toggle('active', on);
        b.textContent = lbl;
      }
    });
    const dock = document.getElementById('launchDock');
    if (dock) dock.dataset.clean = on ? '1' : '0';
    const topBan = document.getElementById('cleanBaseTopBanner');
    if (topBan) topBan.classList.toggle('hidden', !on);
  }

  async function toggleCleanTestMode() {
    try {
      const r = await api('/api/fork/clean-mode', {
        method: 'POST',
        body: JSON.stringify({ enabled: !state.cleanTestMode })
      });
      if (r.ok) {
        state.cleanTestMode = Boolean(r.cleanTestMode);
        syncCleanTestUI();
        if (state.layerData) renderModTable();
        if (state.lastTelemetry) applyTelemetryToDom(state.lastTelemetry);
        showToast(t(state.cleanTestMode ? 'fork.clean.toastOn' : 'fork.clean.toastOff'));
      }
    } catch (_) {}
  }
  document.getElementById('btnCleanTestMode').onclick   = toggleCleanTestMode;
  document.getElementById('playerCleanTestBtn').onclick = toggleCleanTestMode;
  document.getElementById('btnExitCleanBanner').onclick = toggleCleanTestMode;

  document.getElementById('btnOpenForkOw').onclick = () => openFolderTarget('fork_overwrite').catch(() => {});
  document.getElementById('btnAckRebuild').onclick = async () => {
    await api('/api/fork/ack-rebuild', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId })
    }).catch(() => {});
    document.getElementById('forkRebuildBanner').classList.add('hidden');
  };

  document.querySelectorAll('[data-fork-tab]').forEach(btn => {
    btn.onclick = () => {
      state.forkTab = btn.dataset.forkTab;
      document.querySelectorAll('[data-fork-tab]').forEach(b => b.classList.toggle('active', b === btn));
      document.getElementById('forkPaneMount').classList.toggle('active', state.forkTab === 'mount');
      document.getElementById('forkPaneCreate').classList.toggle('active', state.forkTab === 'create');
    };
  });

  document.getElementById('forkBrowseBtn').onclick = async () => {
    try {
      const r = await api('/api/fork/browse', { method: 'POST' });
      if (r.ok && r.path) {
        document.getElementById('forkPathInput').value = r.path;
      }
    } catch (_) {}
  };

  document.getElementById('forkSubmitBtn').onclick = async () => {
    try {
      let payload;
      if (state.forkTab === 'create') {
        const name = (document.getElementById('forkNameInput').value || '').trim() || 'Custom_Fork_Patch';
        payload = { profileId: state.activeProfileId, createEmpty: true, name };
      } else {
        const sourcePath = (document.getElementById('forkPathInput').value || '').trim();
        if (!sourcePath) { showToast(t('fork.toast.errPath')); return; }
        const copyIntoFork = document.getElementById('forkCopyChk').checked;
        payload = { profileId: state.activeProfileId, sourcePath, copyIntoFork };
      }
      const r = await api('/api/fork/add', { method: 'POST', body: JSON.stringify(payload) });
      if (r.ok) {
        document.getElementById('forkPathInput').value = '';
        document.getElementById('forkNameInput').value = '';
        closeForkModal();
        showToast(t('fork.toast.added', { name: r.name }));
        await loadLayers(true);
      } else {
        showToast(t('fork.toast.errPath'));
      }
    } catch (_) {
      showToast(t('fork.toast.errPath'));
    }
  };

  // Settings tab switcher
  document.querySelectorAll('.stab-btn').forEach(btn => {
    btn.onclick = () => {
      document.querySelectorAll('.stab-btn').forEach(b => b.classList.toggle('active', b === btn));
      document.querySelectorAll('.spane').forEach(p => p.classList.toggle('active', p.id === `spane-${btn.dataset.stab}`));
    };
  });

  function renderLanguageGrid() {
    const grid = document.getElementById('langGrid');
    if (!grid) return;
    grid.innerHTML = '';
    i18n.catalog.forEach(loc => {
      const card = document.createElement('button');
      card.className = 'lang-card' + (loc.code === i18n.currentCode ? ' active' : '');
      card.innerHTML = `
        <span class="lang-badge">${loc.badge || loc.code.toUpperCase()}</span>
        <span class="lang-names">
          <span class="lang-native">${loc.nativeName || loc.name}</span>
          <span class="lang-region">${loc.region || loc.name}</span>
        </span>
      `;
      card.onclick = async () => {
        if (loc.code === i18n.currentCode) return;
        await i18n.setLanguage(loc.code);
        await saveSettingPatch({ language: loc.code }, false);
        showToast(t('toast.langChanged', { lang: loc.nativeName || loc.code }));
      };
      grid.appendChild(card);
    });
    const note = document.getElementById('langCommunityNote');
    if (note) note.textContent = t('settings.lang.communityNote', { count: i18n.catalog.length });
  }

  function syncSettingsUI() {
    const s = state.settings;
    const sys = state.systemInfo || {};
    const cpu = sys.cpuThreads || 12;

    renderLanguageGrid();
    applyVisualPreferences();

    document.querySelectorAll('.seg-group').forEach(grp => {
      const key = grp.dataset.setting;
      const curVal = String(s[key]);
      grp.querySelectorAll('.seg-btn').forEach(btn => {
        btn.classList.toggle('active', btn.dataset.val === curVal);
      });
    });

    document.querySelectorAll('.stoggle').forEach(chk => {
      const key = chk.dataset.setting;
      chk.checked = Boolean(s[key]);
    });

    const thDesc = document.getElementById('packThreadsDesc');
    if (thDesc) thDesc.textContent = t('settings.pack.threadsDesc', { cpu });
    const thAuto = document.getElementById('btnThreadsAuto');
    if (thAuto) thAuto.textContent = t('settings.pack.threadsAuto', { cpu });

    const setPath = (id, val) => { const el = document.getElementById(id); if (el) el.textContent = val || '—'; };
    setPath('pathWorkspace', sys.workspacePath);
    setPath('pathProfilesDir', s.profilesDir || sys.profilesDir);
    setPath('pathProfile', sys.activeProfilePath);
    setPath('pathOverwrite', sys.activeOverwritePath);
    setPath('pathGame', sys.activeGameDir);
    setPath('pathCas', s.casCacheDir || sys.casCacheDir);
    setPath('pathConfig', sys.settingsFile);
    if (typeof updateSidebarLiveSummary === 'function') updateSidebarLiveSummary();

    const verEl = document.getElementById('settingsFooterVer');
    if (verEl) verEl.textContent = t('settings.footer.version', { ver: sys.stratumVersion || '0.4.0' });
  }

  async function refreshSettingsFromServer() {
    const d = await api(`/api/settings?profileId=${encodeURIComponent(state.activeProfileId)}`);
    if (d.settings) state.settings = Object.assign(state.settings, d.settings);
    if (d.system) state.systemInfo = d.system;
    syncSettingsUI();
  }

  async function saveSettingPatch(patch, toast = true) {
    state.settings = Object.assign(state.settings, patch);
    syncSettingsUI();
    try {
      const res = await api('/api/settings', { method: 'POST', body: JSON.stringify(patch) });
      if (res.settings) state.settings = Object.assign(state.settings, res.settings);
      syncSettingsUI();
      if (toast) showToast(t('toast.settingsSaved'));
    } catch (_) {}
  }

  // Wire segmented controls & switches inside Settings Monolith
  document.querySelectorAll('.seg-group').forEach(grp => {
    const key = grp.dataset.setting;
    const isNum = grp.dataset.type === 'number';
    grp.querySelectorAll('.seg-btn').forEach(btn => {
      btn.onclick = () => {
        const val = isNum ? Number(btn.dataset.val) : btn.dataset.val;
        saveSettingPatch({ [key]: val });
      };
    });
  });

  document.querySelectorAll('.stoggle').forEach(chk => {
    chk.onchange = () => {
      const key = chk.dataset.setting;
      saveSettingPatch({ [key]: chk.checked });
    };
  });

  document.getElementById('settingsResetBtn').onclick = async () => {
    saveHiddenProfiles([]);
    const res = await api('/api/settings/reset', { method: 'POST' });
    if (res.settings) {
      state.settings = Object.assign(state.settings, res.settings);
      await i18n.setLanguage(state.settings.language || 'en');
      syncSettingsUI();
      await loadProfiles();
      showToast(t('toast.settingsReset'));
    }
  };

  async function openFolderTarget(target) {
    await api('/api/system/open-folder', {
      method: 'POST',
      body: JSON.stringify({ target, profileId: state.activeProfileId })
    });
    showToast(t('toast.folderOpened'));
  }
  document.getElementById('btnOpenLocales').onclick = () => openFolderTarget('locales').catch(() => {});
  document.querySelectorAll('[data-open-folder]').forEach(btn => {
    btn.onclick = () => openFolderTarget(btn.dataset.openFolder).catch(() => {});
  });

  // Re-render all dynamic views cleanly on instant language switch!
  i18n.onChange(() => {
    syncSettingsUI();
    updateDynamicSummaryLabels();
    if (state.layerData) renderModTable();
    if (state.loadOrderData) renderPluginTable();
    updateArchSearchPlaceholder();
    if (state.lastTelemetry) applyTelemetryToDom(state.lastTelemetry);
    if (state.selectedModIdx !== null) openConflictDrawer(state.selectedModIdx);
    if (state.view === 'timemachine') loadSnapshots();
    if (state.view === 'crashes') loadCrashes();
    if (state.view === 'engines') renderEnginesView();
    renderGameRail();
    if (state.gamePickerOpen) renderGamePickerList();
    if (state.view === 'configs') { renderConfigsFileList(); renderFomodMemory(); }
    syncTranslationsHeader();
    if (state.view === 'translations') renderTranslationCandidates();
    loadPreflight();
    loadProfileExternalMods();
    const tc = document.getElementById('transProgressCard');
    if (tc && !tc.classList.contains('hidden')) pollTranslationJob();
  });

  // ---- VIEW & MODE SWITCHING ----
  function applyUxModeBodyClass() {
    document.body.classList.toggle('mode-player', state.mode === 'player');
    document.body.classList.toggle('mode-architect', state.mode !== 'player');
  }

  function switchView(viewName) {
    if (state.settingsOpen) closeSettings();
    if (state.gamePickerOpen) closeGamePicker();
    state.view = viewName;
    document.querySelectorAll('.view').forEach(v => v.classList.remove('active'));
    const target = document.getElementById(`view-${viewName}`);
    if (target) target.classList.add('active');

    document.querySelectorAll('.nav-item[data-view]').forEach(b => b.classList.toggle('active', b.dataset.view === viewName));
    if (viewName === 'player' || viewName === 'architect') {
      state.mode = viewName;
      document.querySelectorAll('.mode-btn').forEach(b => b.classList.toggle('active', b.dataset.mode === state.mode));
      applyUxModeBodyClass();
    }
    if (viewName === 'timemachine') loadSnapshots();
    if (viewName === 'crashes') loadCrashes();
    if (viewName === 'engines') loadEngines(false);
    if (viewName === 'configs') { loadConfigFiles(false); loadFomodMemory(); }
    if (viewName === 'nexus') loadNexusAccount(true);
    if (viewName === 'translations') { syncTranslationsHeader(); checkRunningTranslationJob(); }
    syncGameRailActive();
    if (typeof updateSidebarLiveSummary === 'function') updateSidebarLiveSummary();
    if (typeof syncHeroCanvasLoop === 'function') syncHeroCanvasLoop();
  }

  document.querySelectorAll('.nav-item[data-view]').forEach(b => b.addEventListener('click', () => switchView(b.dataset.view)));
  document.querySelectorAll('.mode-btn').forEach(b => b.addEventListener('click', () => {
    const m = b.dataset.mode;
    if (m === 'player' || m === 'architect') {
      state.mode = m;
      applyUxModeBodyClass();
      saveSettingPatch({ defaultMode: m }, false);
    }
    switchView(m);
  }));
  const btnSideUnlockPro = document.getElementById('btnSideUnlockPro');
  if (btnSideUnlockPro) {
    btnSideUnlockPro.onclick = () => {
      state.mode = 'architect';
      applyUxModeBodyClass();
      saveSettingPatch({ defaultMode: 'architect' }, false);
      switchView('architect');
    };
  }
  const goArchBtn = document.getElementById('playerGoArchBtn');
  if (goArchBtn) goArchBtn.onclick = () => switchView('architect');
  const goNexBtn = document.getElementById('playerGoNexusBtn');
  if (goNexBtn) goNexBtn.onclick = () => switchView('nexus');
  const goTransBtn = document.getElementById('playerGoTransBtn');
  if (goTransBtn) goTransBtn.onclick = () => switchView('translations');

  // ---- BROWSER-GRADE PROFILE TABS, PROFILE MANAGER, CONTEXT MENU, RENAME, CLONE & 3-MODE SAFE DELETE ----
  const isRuUi = () => (i18n && i18n.currentCode === 'ru');
  const L = (ru, en) => (isRuUi() ? ru : en);
  const profLabel = (p) => (p && (p.displayName || p.name)) || '';

  let pendingDelProfile = null;
  let pendingDelStorage = null;
  let pendingRenameProfile = null;
  let pmOpen = false;

  function getClosedTabs() {
    try {
      const v = JSON.parse(localStorage.getItem('stratum_hidden_profiles') || '[]');
      return Array.isArray(v) ? v : [];
    } catch (_) { return []; }
  }
  function saveClosedTabs(arr) {
    try { localStorage.setItem('stratum_hidden_profiles', JSON.stringify(arr)); } catch (_) {}
  }
  function getHiddenProfiles() { return getClosedTabs(); }
  function saveHiddenProfiles(arr) { saveClosedTabs(arr); }

  function saveLastProfile(pid) {
    try { if (pid) localStorage.setItem('stratum_last_profile', pid); } catch (_) {}
  }

  function rankProfile(p) {
    if (p.id && p.id.startsWith('custom-nexus_')) return 0;
    if (p.id && p.id.startsWith('custom-clone_')) return 1;
    if (p.id && p.id.startsWith('custom-')) return 2;
    return 3;
  }

  function syncVisibleProfilesFromAll() {
    const raw = (state.allProfiles || []).slice().sort((a, b) => rankProfile(a) - rankProfile(b));
    state.allProfiles = raw;
    const closed = new Set(getClosedTabs());
    let visible = raw.filter(p => !closed.has(p.id));
    if (!visible.length && raw.length) {
      // Always keep at least one tab open so the workspace is never empty
      const firstId = raw[0].id;
      saveClosedTabs(raw.slice(1).map(x => x.id));
      visible = [raw[0]];
    }
    state.profiles = visible;
  }

  function switchToProfile(pid, reopenIfClosed = true) {
    if (!pid) return;
    if (reopenIfClosed) {
      const closed = getClosedTabs();
      if (closed.includes(pid)) {
        saveClosedTabs(closed.filter(x => x !== pid));
        syncVisibleProfilesFromAll();
      }
    }
    if (state.activeProfileId === pid && state.layerData && state.layerData.profileId === pid) {
      renderProfileTabs();
      return;
    }
    state.activeProfileId = pid;
    saveLastProfile(pid);
    state.selectedModIdx = null;
    const drawer = document.getElementById('conflictDrawer');
    if (drawer) drawer.classList.add('hidden');
    resetTranslationsForProfileSwitch();
    renderProfileTabs();
    renderGameRail();
    syncTranslationsHeader();
    loadLayers(false);
  }

  function closeTabNonDestructive(prof) {
    if (!prof) return;
    if (state.profiles.length <= 1) {
      showToast(L('Нельзя закрыть последнюю открытую вкладку.', 'Cannot close the last open tab.'));
      return;
    }
    const idx = state.profiles.findIndex(x => x.id === prof.id);
    const closed = getClosedTabs();
    if (!closed.includes(prof.id)) {
      closed.push(prof.id);
      saveClosedTabs(closed);
    }
    syncVisibleProfilesFromAll();
    if (state.activeProfileId === prof.id) {
      const next = state.profiles[Math.min(idx, state.profiles.length - 1)] || state.profiles[0];
      if (next) {
        state.activeProfileId = next.id;
        saveLastProfile(next.id);
        state.selectedModIdx = null;
        resetTranslationsForProfileSwitch();
        loadLayers(false);
      }
    }
    renderProfileTabs();
    renderGameRail();
    if (pmOpen) renderProfileManagerList();
    showToast(L(`Вкладка «${profLabel(prof)}» закрыта (файлы сохранены — вернуть через ☰)`, `Tab "${profLabel(prof)}" closed (files kept — reopen via ☰)`));
  }

  function closeOtherTabs(keepProfileId) {
    const keepId = keepProfileId || state.activeProfileId;
    if (!keepId || state.allProfiles.length <= 1) return;
    const toClose = state.allProfiles.filter(p => p.id !== keepId).map(p => p.id);
    saveClosedTabs(toClose);
    syncVisibleProfilesFromAll();
    if (state.activeProfileId !== keepId) {
      switchToProfile(keepId, true);
    } else {
      renderProfileTabs();
      renderGameRail();
    }
    if (pmOpen) renderProfileManagerList();
    showToast(L('Лишние вкладки закрыты (файлы не удалены)', 'Other tabs closed (files preserved on disk)'));
  }

  function closeOtherGameTabs(keepEngineId) {
    if (!keepEngineId) return;
    const toClose = state.allProfiles.filter(p => p.engineId !== keepEngineId).map(p => p.id);
    if (toClose.length === state.allProfiles.length) return;
    saveClosedTabs(toClose);
    syncVisibleProfilesFromAll();
    if (!state.profiles.some(p => p.id === state.activeProfileId) && state.profiles[0]) {
      switchToProfile(state.profiles[0].id, true);
    } else {
      renderProfileTabs();
      renderGameRail();
    }
    if (pmOpen) renderProfileManagerList();
    showToast(L('Оставлены только вкладки выбранной игры', 'Kept tabs for the selected game only'));
  }

  function reopenAllTabs() {
    saveClosedTabs([]);
    syncVisibleProfilesFromAll();
    renderProfileTabs();
    renderGameRail();
    if (pmOpen) renderProfileManagerList();
    showToast(L(`Открыто вкладок: ${state.profiles.length}`, `Reopened all ${state.profiles.length} tabs`));
  }

  async function cloneProfileZeroCopy(prof) {
    if (!prof) return;
    const newName = `${profLabel(prof)} (${L('Клон', 'Clone')})`;
    showToast(L(`Создаю Zero-Copy клон «${profLabel(prof)}»...`, `Creating Zero-Copy clone of "${profLabel(prof)}"...`));
    try {
      const r = await api('/api/profiles/clone', {
        method: 'POST',
        body: JSON.stringify({ profileId: prof.id, newName })
      });
      if (r && r.ok && r.profileId) {
        await loadProfiles(r.profileId);
        showToast(L(`✓ Zero-Copy клон «${r.displayName}» создан (0 МБ копирования модов!)`, `✓ Zero-Copy clone "${r.displayName}" created (0 MB mod copy!)`));
      } else {
        showToast(L('Не удалось клонировать профиль', 'Failed to clone profile'));
      }
    } catch (_) {
      showToast(L('Ошибка клонирования профиля', 'Profile clone failed'));
    }
  }

  // ---- CINEMATIC BLURRED PURGE / DELETE PROGRESS OVERLAY ----
  function openPurgeOverlay({ mode = 'rose', eyebrow = '', title = '', sub = '', icon = '🗑' }) {
    const ov = document.getElementById('purgeOverlay');
    const sh = document.getElementById('monolithShell');
    if (!ov) return;
    ov.classList.remove('mode-amber', 'mode-done');
    if (mode === 'amber') ov.classList.add('mode-amber');
    const ic = document.getElementById('purgeIcon');
    const eb = document.getElementById('purgeEyebrow');
    const tl = document.getElementById('purgeTitle');
    const sb = document.getElementById('purgeSub');
    const bf = document.getElementById('purgeBarFill');
    const pc = document.getElementById('purgePct');
    const fl = document.getElementById('purgeFiles');
    const fr = document.getElementById('purgeFreed');
    const cu = document.getElementById('purgeCurrent');
    if (ic) ic.textContent = icon;
    if (eb) eb.textContent = eyebrow || L('STRATUM • ОЧИСТКА ХРАНИЛИЩА', 'STRATUM • STORAGE PURGE');
    if (tl) tl.textContent = title || L('Удаление...', 'Deleting...');
    if (sb) sb.textContent = sub || L('Подготовка к безопасному удалению...', 'Preparing safe cleanup...');
    if (bf) { bf.style.width = '0%'; bf.classList.add('indeterminate'); }
    if (pc) pc.textContent = '...';
    if (fl) fl.textContent = '0';
    if (fr) fr.textContent = '0 B';
    if (cu) cu.textContent = L('Подсчёт файлов...', 'Scanning files...');
    if (sh) sh.classList.add('purge-active');
    ov.classList.add('open');
    ov.setAttribute('aria-hidden', 'false');
  }

  function updatePurgeOverlay(st) {
    if (!st) return;
    const bf = document.getElementById('purgeBarFill');
    const pc = document.getElementById('purgePct');
    const fl = document.getElementById('purgeFiles');
    const fr = document.getElementById('purgeFreed');
    const cu = document.getElementById('purgeCurrent');
    const sb = document.getElementById('purgeSub');

    const hasTotal = (st.totalFiles > 0 || st.totalBytes > 0);
    const pct = Math.max(0, Math.min(100, Number(st.percent || 0)));
    if (bf) {
      if (st.phase === 'scanning' && !hasTotal) {
        bf.classList.add('indeterminate');
      } else {
        bf.classList.remove('indeterminate');
        bf.style.width = `${st.done ? 100 : Math.max(pct, 3)}%`;
      }
    }
    if (pc) pc.textContent = (st.phase === 'scanning' && !hasTotal) ? '...' : `${st.done ? 100 : pct}%`;
    if (fl) {
      fl.textContent = st.totalFiles > 0
        ? `${formatNumber(st.deletedFiles || 0)} / ${formatNumber(st.totalFiles)}`
        : formatNumber(st.deletedFiles || 0);
    }
    if (fr) fr.textContent = formatBytes(st.freedBytes || 0);
    if (sb) {
      if (st.phase === 'scanning') {
        sb.textContent = L('Подсчёт файлов и слоёв профиля...', 'Scanning profile files and layers...');
      } else if (st.phase === 'deleting') {
        sb.textContent = st.mode === 'clean_downloads'
          ? L('Безопасное удаление скачанных архивов из downloads\\...', 'Safely purging downloaded archives from downloads\\...')
          : L('Безопасное удаление слоёв профиля с диска...', 'Safely removing profile layers from disk...');
      }
    }
    if (cu && st.currentItem) {
      cu.textContent = st.currentItem;
    }
  }

  function finishPurgeOverlay(title, sub, freedBytes, deletedFiles) {
    const ov = document.getElementById('purgeOverlay');
    const ic = document.getElementById('purgeIcon');
    const eb = document.getElementById('purgeEyebrow');
    const tl = document.getElementById('purgeTitle');
    const sb = document.getElementById('purgeSub');
    const bf = document.getElementById('purgeBarFill');
    const pc = document.getElementById('purgePct');
    const fl = document.getElementById('purgeFiles');
    const fr = document.getElementById('purgeFreed');
    const cu = document.getElementById('purgeCurrent');
    if (ov) { ov.classList.remove('mode-amber'); ov.classList.add('mode-done'); }
    if (ic) ic.textContent = '✓';
    if (eb) eb.textContent = L('STRATUM • ГОТОВО', 'STRATUM • COMPLETE');
    if (tl) tl.textContent = title;
    if (sb) sb.textContent = sub;
    if (bf) { bf.classList.remove('indeterminate'); bf.style.width = '100%'; }
    if (pc) pc.textContent = '100%';
    if (typeof deletedFiles === 'number' && fl) fl.textContent = formatNumber(deletedFiles);
    if (typeof freedBytes === 'number' && fr) fr.textContent = formatBytes(freedBytes);
    if (cu) cu.textContent = L('Операция завершена без ошибок', 'Operation completed cleanly');
  }

  function closePurgeOverlay() {
    const ov = document.getElementById('purgeOverlay');
    const sh = document.getElementById('monolithShell');
    if (ov) {
      ov.classList.remove('open', 'mode-amber', 'mode-done');
      ov.setAttribute('aria-hidden', 'true');
    }
    if (sh) sh.classList.remove('purge-active');
  }

  async function waitPurgeJob(expectedJobId) {
    while (true) {
      await new Promise(res => setTimeout(res, 110));
      const st = await api('/api/profiles/delete/status');
      if (expectedJobId && st.jobId && st.jobId !== expectedJobId) return st;
      updatePurgeOverlay(st);
      if (st.done || !st.running) return st;
    }
  }

  async function cleanProfileDownloads(prof) {
    if (!prof || prof.isBuiltIn) return;
    openPurgeOverlay({
      mode: 'amber',
      icon: '🧹',
      eyebrow: L('STRATUM • ОЧИСТКА КЭША DOWNLOADS', 'STRATUM • DOWNLOADS CLEANUP'),
      title: L(`Очистка архивов «${profLabel(prof)}»`, `Cleaning Archives "${profLabel(prof)}"`),
      sub: L('Поиск и удаление .zip / .7z / .rar в папке downloads\\ (моды останутся целы)...', 'Scanning & purging archives in downloads\\ (installed mods stay intact)...')
    });
    try {
      const r = await api('/api/profiles/clean-downloads', {
        method: 'POST',
        body: JSON.stringify({ profileId: prof.id, async: true })
      });
      let finalFiles = r.removedFiles || 0;
      let finalFreed = r.freedBytes || 0;
      if (r && r.ok && r.async) {
        const st = await waitPurgeJob(r.jobId);
        finalFiles = st.deletedFiles || 0;
        finalFreed = st.freedBytes || 0;
      }
      finishPurgeOverlay(
        finalFiles > 0 ? L('Архивы downloads очищены!', 'Downloads Cache Cleaned!') : L('Папка downloads уже чиста', 'Downloads Already Clean'),
        finalFiles > 0
          ? L(`Удалено архивов: ${formatNumber(finalFiles)} • Освобождено ${formatBytes(finalFreed)}`, `Removed ${formatNumber(finalFiles)} archives • Freed ${formatBytes(finalFreed)}`)
          : L('Лишних архивов не обнаружено', 'No archive files found'),
        finalFreed,
        finalFiles
      );
      await new Promise(res => setTimeout(res, 720));
      closePurgeOverlay();
      if (finalFiles > 0) {
        showToast(L(`🧹 Очищено архивов: ${finalFiles} • освобождено ${formatBytes(finalFreed)}`, `🧹 Purged ${finalFiles} archives • freed ${formatBytes(finalFreed)}`));
      } else {
        showToast(L('Папка downloads уже чиста', 'Downloads cache is already empty'));
      }
      if (prof.id === state.activeProfileId) loadProfileStorage();
    } catch (_) {
      closePurgeOverlay();
      showToast(L('Не удалось очистить архивы downloads', 'Failed to clean downloads cache'));
    }
  }

  // ---- INLINE RENAME PROFILE MODAL ----
  function openRenameProfileModal(prof) {
    if (!prof || prof.isBuiltIn || !(prof.id && prof.id.startsWith('custom-'))) {
      showToast(L('Встроенные демо-профили переименовать нельзя', 'Built-in profiles cannot be renamed'));
      return;
    }
    pendingRenameProfile = prof;
    const inp = document.getElementById('renameProfInput');
    if (inp) {
      inp.value = profLabel(prof);
      setTimeout(() => { inp.focus(); inp.select(); }, 40);
    }
    const foot = document.getElementById('renameProfFoot');
    if (foot) foot.textContent = `${prof.gameTag || 'STRATUM'} • ${prof.slug || prof.id}`;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('renameProfileStage');
    st.classList.add('open');
    st.setAttribute('aria-hidden', 'false');
  }
  function closeRenameProfileModal() {
    pendingRenameProfile = null;
    if (!state.settingsOpen && !state.forkModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('renameProfileStage');
    if (st) {
      st.classList.remove('open');
      st.setAttribute('aria-hidden', 'true');
    }
  }
  async function saveRenameProfile() {
    if (!pendingRenameProfile) return;
    const inp = document.getElementById('renameProfInput');
    const newName = (inp ? inp.value : '').trim();
    if (!newName) {
      showToast(L('Введите название профиля', 'Please enter a profile name'));
      return;
    }
    const targetId = pendingRenameProfile.id;
    closeRenameProfileModal();
    try {
      const r = await api('/api/profiles/rename', {
        method: 'POST',
        body: JSON.stringify({ profileId: targetId, displayName: newName })
      });
      if (r && r.ok) {
        const hit = state.allProfiles.find(x => x.id === targetId);
        if (hit) hit.displayName = r.displayName;
        syncVisibleProfilesFromAll();
        renderProfileTabs();
        if (pmOpen) renderProfileManagerList();
        if (state.activeProfileId === targetId) updateDynamicSummaryLabels();
        showToast(L(`✓ Профиль переименован: «${r.displayName}»`, `✓ Renamed to "${r.displayName}"`));
      }
    } catch (_) {
      showToast(L('Не удалось переименовать профиль', 'Rename failed'));
    }
  }
  const btnRenClose = document.getElementById('renameProfCloseBtn');
  if (btnRenClose) btnRenClose.onclick = closeRenameProfileModal;
  const btnRenCancel = document.getElementById('renameProfCancelBtn');
  if (btnRenCancel) btnRenCancel.onclick = closeRenameProfileModal;
  const renBg = document.getElementById('renameProfileBackdrop');
  if (renBg) renBg.onclick = closeRenameProfileModal;
  const btnRenSave = document.getElementById('renameProfSaveBtn');
  if (btnRenSave) btnRenSave.onclick = saveRenameProfile;
  const renInp = document.getElementById('renameProfInput');
  if (renInp) renInp.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') saveRenameProfile();
    else if (e.key === 'Escape') closeRenameProfileModal();
  });

  // ---- 3-MODE SAFE DELETE / CLOSE PROFILE MODAL ----
  function syncDeleteModalSelection() {
    const checked = document.querySelector('input[name="delProfMode"]:checked');
    const mode = checked ? checked.value : 'close';
    document.querySelectorAll('.del-mode-card').forEach(card => {
      card.classList.toggle('selected', card.dataset.delMode === mode);
    });
    const btn = document.getElementById('delProfConfirmBtn');
    if (!btn) return;
    btn.classList.remove('cyan', 'amber', 'rose');
    if (mode === 'close') {
      btn.classList.add('cyan');
      btn.textContent = L('✕ Закрыть вкладку', '✕ Close Tab');
    } else if (mode === 'config') {
      btn.classList.add('amber');
      btn.textContent = L('📄 Удалить только профиль', '📄 Delete Config Only');
    } else {
      const sz = pendingDelStorage ? formatBytes(pendingDelStorage.totalBytes || 0) : '';
      btn.classList.add('rose');
      btn.textContent = sz
        ? L(`🗑 Удалить всё (${sz})`, `🗑 Delete All (${sz})`)
        : L('🗑 Удалить всё с диска', '🗑 Delete Everything');
    }
  }

  document.querySelectorAll('input[name="delProfMode"]').forEach(r => {
    r.addEventListener('change', syncDeleteModalSelection);
  });

  async function openDeleteProfileModal(prof, defaultMode = 'close') {
    if (!prof) return;
    closeTabContextMenu();
    closeProfileManager();
    pendingDelProfile = prof;
    pendingDelStorage = null;

    const isCustom = Boolean(prof.id && prof.id.startsWith('custom-') && !prof.isBuiltIn);
    const titleEl = document.getElementById('delProfTitle');
    const subEl   = document.getElementById('delProfSub');
    const descEl  = document.getElementById('delProfDesc');
    const stCard  = document.getElementById('delStorageCard');
    const runWarn = document.getElementById('delRunningWarn');
    const cardCfg = document.getElementById('delCardConfig');
    const cardFul = document.getElementById('delCardFull');
    const freePill = document.getElementById('delFreeSpacePill');

    if (titleEl) titleEl.textContent = L(`Управление профилем «${profLabel(prof)}»`, `Manage Profile "${profLabel(prof)}"`);
    if (subEl) subEl.textContent = `${prof.gameName || prof.gameTag || 'STRATUM'} • ${prof.slug || prof.id}`;
    if (descEl) {
      descEl.textContent = isCustom
        ? L('Выберите действие: закрыть вкладку без удаления файлов, убрать только .stratum или полностью очистить профиль с диска.', 'Choose an action: close tab without deleting files, remove .stratum only, or permanently delete all profile files.')
        : L('Это встроенный системный профиль — его файлы защищены от удаления, но вкладку можно скрыть и вернуть позже через «☰».', 'This is a built-in profile — its files are protected, and you can hide or reopen its tab anytime via ☰.');
    }

    if (cardCfg) cardCfg.classList.toggle('hidden', !isCustom);
    if (cardFul) cardFul.classList.toggle('hidden', !isCustom);
    if (cardCfg) cardCfg.classList.remove('disabled');
    if (cardFul) cardFul.classList.remove('disabled');
    if (runWarn) runWarn.classList.add('hidden');
    if (stCard) stCard.classList.toggle('hidden', !isCustom);
    if (freePill) freePill.textContent = '...';

    const targetMode = (isCustom && (defaultMode === 'config' || defaultMode === 'full')) ? defaultMode : 'close';
    const targetRadio = document.querySelector(`input[name="delProfMode"][value="${targetMode}"]`);
    if (targetRadio) targetRadio.checked = true;
    syncDeleteModalSelection();

    document.getElementById('delProfFoot').textContent = `${prof.gameTag || 'STRATUM'} • ${prof.slug || prof.id}`;
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('deleteProfileStage');
    st.classList.add('open');
    st.setAttribute('aria-hidden', 'false');

    if (isCustom) {
      ['delStMods', 'delStDl', 'delStOw', 'delStTotal'].forEach(id => {
        const el = document.getElementById(id);
        if (el) el.textContent = '...';
      });
      try {
        const info = await api(`/api/profiles/storage?profileId=${encodeURIComponent(prof.id)}`);
        if (!pendingDelProfile || pendingDelProfile.id !== prof.id) return;
        pendingDelStorage = info;
        if (info && info.ok) {
          document.getElementById('delStMods').textContent  = formatBytes(info.modsBytes || 0);
          document.getElementById('delStDl').textContent    = formatBytes(info.downloadsBytes || 0);
          document.getElementById('delStOw').textContent    = formatBytes((info.overwriteBytes || 0) + (info.userForkBytes || 0) + (info.snapshotsBytes || 0));
          document.getElementById('delStTotal').textContent = formatBytes(info.totalBytes || 0);
          if (freePill) freePill.textContent = `-${formatBytes(info.totalBytes || 0)}`;
          if (info.isRunning) {
            if (runWarn) runWarn.classList.remove('hidden');
            if (cardCfg) cardCfg.classList.add('disabled');
            if (cardFul) cardFul.classList.add('disabled');
            const closeRadio = document.querySelector('input[name="delProfMode"][value="close"]');
            if (closeRadio) closeRadio.checked = true;
          }
          syncDeleteModalSelection();
        }
      } catch (_) {}
    }
  }

  function closeDeleteProfileModal() {
    pendingDelProfile = null;
    pendingDelStorage = null;
    if (!state.settingsOpen && !state.forkModalOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    const st = document.getElementById('deleteProfileStage');
    st.classList.remove('open');
    st.setAttribute('aria-hidden', 'true');
  }
  const btnDelClose = document.getElementById('delProfCloseBtn');
  if (btnDelClose) btnDelClose.onclick = closeDeleteProfileModal;
  const btnDelCancel = document.getElementById('delProfCancelBtn');
  if (btnDelCancel) btnDelCancel.onclick = closeDeleteProfileModal;
  const delBg = document.getElementById('deleteProfileBackdrop');
  if (delBg) delBg.onclick = closeDeleteProfileModal;

  const btnDelConfirm = document.getElementById('delProfConfirmBtn');
  if (btnDelConfirm) {
    btnDelConfirm.onclick = async () => {
      if (!pendingDelProfile) return;
      const prof = pendingDelProfile;
      const snapStorage = pendingDelStorage;
      const checked = document.querySelector('input[name="delProfMode"]:checked');
      const mode = checked ? checked.value : 'close';
      const isCustom = Boolean(prof.id && prof.id.startsWith('custom-') && !prof.isBuiltIn);
      closeDeleteProfileModal();

      if (mode === 'close' || !isCustom) {
        closeTabNonDestructive(prof);
        return;
      }

      const deleteFiles = (mode === 'full');
      openPurgeOverlay({
        mode: deleteFiles ? 'rose' : 'amber',
        icon: deleteFiles ? '🗑' : '📄',
        eyebrow: deleteFiles
          ? L('STRATUM • ПОЛНОЕ УДАЛЕНИЕ ПРОФИЛЯ', 'STRATUM • FULL PROFILE PURGE')
          : L('STRATUM • УДАЛЕНИЕ КОНФИГА', 'STRATUM • REMOVING PROFILE CONFIG'),
        title: L(`Удаление «${profLabel(prof)}»`, `Deleting "${profLabel(prof)}"`),
        sub: deleteFiles
          ? L('Удаляем моды, архивы и изолированные сохранения профиля...', 'Deleting profile mods, archives and isolated saves...')
          : L('Удаляем файл конфигурации .stratum (файлы модов останутся)...', 'Removing .stratum config file (mod files stay on disk)...')
      });

      try {
        const r = await api('/api/profiles/delete', {
          method: 'POST',
          body: JSON.stringify({
            profileId: prof.id,
            deleteFiles,
            async: true,
            expectedFiles: (deleteFiles && snapStorage && snapStorage.totalFiles) ? snapStorage.totalFiles : 0,
            expectedBytes: (deleteFiles && snapStorage && snapStorage.totalBytes) ? snapStorage.totalBytes : 0
          })
        });
        let okFinal = Boolean(r && r.ok);
        let freedFinal = 0;
        let filesFinal = 0;
        if (r && r.ok && r.async) {
          const st = await waitPurgeJob(r.jobId);
          okFinal    = Boolean(st && st.ok);
          freedFinal = (st && st.freedBytes) || 0;
          filesFinal = (st && st.deletedFiles) || 0;
        }
        if (okFinal) {
          saveClosedTabs(getClosedTabs().filter(x => x !== prof.id));
          finishPurgeOverlay(
            deleteFiles ? L('Профиль и файлы удалены!', 'Profile & Files Deleted!') : L('Конфиг профиля удалён!', 'Profile Config Removed!'),
            deleteFiles
              ? L(`Удалено файлов: ${formatNumber(filesFinal)} • Освобождено ${formatBytes(freedFinal)}`, `Deleted ${formatNumber(filesFinal)} files • Freed ${formatBytes(freedFinal)}`)
              : L('Папка с модами и сейвами сохранена на диске', 'Profile folder preserved on disk'),
            freedFinal,
            filesFinal
          );
          if (state.activeProfileId === prof.id) {
            state.activeProfileId = '';
            saveLastProfile('');
          }
          await new Promise(res => setTimeout(res, 720));
          closePurgeOverlay();
          await loadProfiles();
          showToast(deleteFiles
            ? L(`🗑 Профиль «${profLabel(prof)}» удалён • освобождено ${formatBytes(freedFinal)}`, `🗑 Deleted "${profLabel(prof)}" • freed ${formatBytes(freedFinal)}`)
            : L(`📄 Конфиг профиля «${profLabel(prof)}» удалён (папка сохранена)`, `📄 Removed "${profLabel(prof)}" config (files kept)`));
        } else {
          closePurgeOverlay();
          showToast(L('Не удалось удалить профиль', 'Failed to delete profile'));
        }
      } catch (e) {
        closePurgeOverlay();
        if (String(e && e.message || '').includes('409')) {
          showToast(L('⚠ Нельзя удалить запущенный профиль — сначала закройте игру', '⚠ Cannot delete a running profile — close the game first'));
        } else {
          showToast(L('Не удалось удалить профиль', 'Failed to delete profile'));
        }
      }
    };
  }

  // ---- PROFILE MANAGER POPOVER (OPEN & CLOSED TABS) ----
  function closeProfileManager() {
    pmOpen = false;
    const pop = document.getElementById('profileManagerPopover');
    const bg  = document.getElementById('pmBackdrop');
    const btn = document.getElementById('btnProfileManager');
    if (pop) pop.classList.add('hidden');
    if (bg) bg.classList.add('hidden');
    if (btn) btn.setAttribute('aria-expanded', 'false');
  }
  function openProfileManager() {
    closeTabContextMenu();
    pmOpen = true;
    const pop = document.getElementById('profileManagerPopover');
    const bg  = document.getElementById('pmBackdrop');
    const btn = document.getElementById('btnProfileManager');
    if (btn && pop) {
      const rect = btn.getBoundingClientRect();
      const rightOff = Math.max(12, window.innerWidth - rect.right);
      pop.style.top = `${Math.round(rect.bottom + 8)}px`;
      pop.style.right = `${Math.round(rightOff)}px`;
    }
    if (bg) bg.classList.remove('hidden');
    if (pop) pop.classList.remove('hidden');
    if (btn) btn.setAttribute('aria-expanded', 'true');
    const inp = document.getElementById('pmSearchInput');
    if (inp) { inp.value = ''; setTimeout(() => inp.focus(), 20); }
    renderProfileManagerList();
  }

  function renderProfileManagerList() {
    const list = document.getElementById('pmList');
    const pill = document.getElementById('pmCountPill');
    if (!list) return;
    const q = (document.getElementById('pmSearchInput')?.value || '').trim().toLowerCase();
    const closedSet = new Set(getClosedTabs());

    const matches = (state.allProfiles || []).filter(p => {
      if (!q) return true;
      return profLabel(p).toLowerCase().includes(q) ||
             (p.slug || '').toLowerCase().includes(q) ||
             (p.gameName || '').toLowerCase().includes(q) ||
             (p.gameTag || '').toLowerCase().includes(q);
    });
    const openList   = matches.filter(p => !closedSet.has(p.id));
    const closedList = matches.filter(p => closedSet.has(p.id));
    if (pill) pill.textContent = `${openList.length} / ${state.allProfiles.length}`;

    list.innerHTML = '';
    const appendGroup = (title, items, isClosedGroup) => {
      if (!items.length) return;
      const hdr = document.createElement('div');
      hdr.className = 'pm-section-lbl';
      hdr.innerHTML = `<span>${escHtml(title)}</span><span>${items.length}</span>`;
      list.appendChild(hdr);

      items.forEach(p => {
        const row = document.createElement('div');
        const isAct = (!isClosedGroup && p.id === state.activeProfileId);
        const isCustom = Boolean(p.id && p.id.startsWith('custom-') && !p.isBuiltIn);
        row.className = 'pm-row' + (isAct ? ' active' : '') + (isClosedGroup ? ' closed' : '');
        row.innerHTML = `
          <span class="profile-tag">${escHtml(p.gameTag || 'VFS')}</span>
          <div class="pm-row-info">
            <div class="pm-row-name">${escHtml(profLabel(p))}</div>
            <div class="pm-row-sub">${escHtml(p.gameName || '')} • ${escHtml(p.slug || p.id)}</div>
          </div>
          <div class="pm-row-actions">
            ${isClosedGroup
              ? `<button class="pm-ic-btn reopen" data-act="reopen">${L('Открыть', 'Open')}</button>`
              : (state.profiles.length > 1 ? `<button class="pm-ic-btn" data-act="close" title="${L('Закрыть вкладку', 'Close tab')}">✕</button>` : '')}
            ${isCustom ? `<button class="pm-ic-btn" data-act="rename" title="${L('Переименовать', 'Rename')}">✎</button>` : ''}
            <button class="pm-ic-btn" data-act="clone" title="${L('Zero-Copy клон (0 МБ)', 'Zero-Copy Clone (0 MB)')}">⧉</button>
            <button class="pm-ic-btn danger" data-act="delete" title="${L('Удалить профиль...', 'Delete profile...')}">🗑</button>
          </div>
        `;
        row.onclick = (e) => {
          const actBtn = e.target.closest('[data-act]');
          if (actBtn) {
            e.stopPropagation();
            const act = actBtn.dataset.act;
            if (act === 'reopen') { switchToProfile(p.id, true); closeProfileManager(); }
            else if (act === 'close') closeTabNonDestructive(p);
            else if (act === 'rename') { closeProfileManager(); openRenameProfileModal(p); }
            else if (act === 'clone') { closeProfileManager(); cloneProfileZeroCopy(p); }
            else if (act === 'delete') openDeleteProfileModal(p, isCustom ? 'full' : 'close');
            return;
          }
          switchToProfile(p.id, true);
          closeProfileManager();
        };
        list.appendChild(row);
      });
    };

    appendGroup(L('Открытые вкладки', 'Open Tabs'), openList, false);
    appendGroup(L('Закрытые (скрытые) профили — файлы на диске', 'Closed Profiles — Files Preserved'), closedList, true);
    if (!openList.length && !closedList.length) {
      list.innerHTML = `<div class="loading-state">${L('Профили не найдены', 'No matching profiles')}</div>`;
    }
  }

  const btnPm = document.getElementById('btnProfileManager');
  if (btnPm) btnPm.onclick = () => (pmOpen ? closeProfileManager() : openProfileManager());
  const btnPmClose = document.getElementById('pmCloseBtn');
  if (btnPmClose) btnPmClose.onclick = closeProfileManager;
  const pmBg = document.getElementById('pmBackdrop');
  if (pmBg) pmBg.onclick = closeProfileManager;
  const pmSearch = document.getElementById('pmSearchInput');
  if (pmSearch) pmSearch.addEventListener('input', renderProfileManagerList);
  const btnPmCloseOthers = document.getElementById('pmCloseOthersBtn');
  if (btnPmCloseOthers) btnPmCloseOthers.onclick = () => closeOtherTabs(state.activeProfileId);
  const btnPmReopenAll = document.getElementById('pmReopenAllBtn');
  if (btnPmReopenAll) btnPmReopenAll.onclick = reopenAllTabs;
  const btnPmNew = document.getElementById('pmNewCollectionBtn');
  if (btnPmNew) btnPmNew.onclick = () => { closeProfileManager(); switchView('nexus'); };

  // ---- RIGHT-CLICK TAB CONTEXT MENU ----
  function closeTabContextMenu() {
    const m = document.getElementById('tabContextMenu');
    if (m) m.classList.add('hidden');
  }

  function openTabContextMenu(prof, clientX, clientY) {
    closeProfileManager();
    const m = document.getElementById('tabContextMenu');
    if (!m || !prof) return;
    const isCustom = Boolean(prof.id && prof.id.startsWith('custom-') && !prof.isBuiltIn);
    const canClose = state.profiles.length > 1;
    const items = [
      { label: L('✕  Закрыть вкладку (файлы останутся)', '✕  Close Tab (Keep Files)'), disabled: !canClose, fn: () => closeTabNonDestructive(prof) },
      { label: L('⊘  Закрыть остальные вкладки', '⊘  Close Other Tabs'), disabled: state.profiles.length <= 1, fn: () => closeOtherTabs(prof.id) },
      { label: L(`⊘  Закрыть вкладки других игр (оставить ${prof.gameTag})`, `⊘  Close Other Games (Keep ${prof.gameTag})`), disabled: !state.profiles.some(x => x.engineId !== prof.engineId), fn: () => closeOtherGameTabs(prof.engineId) },
      { sep: true },
      { label: L('✎  Переименовать профиль...', '✎  Rename Profile...'), disabled: !isCustom, fn: () => openRenameProfileModal(prof) },
      { label: L('⧉  Клонировать профиль (Zero-Copy, 0 МБ)', '⧉  Clone Profile (Zero-Copy, 0 MB)'), fn: () => cloneProfileZeroCopy(prof) },
      { label: L('📂  Открыть папку профиля', '📂  Open Profile Folder'), fn: () => api('/api/system/open-folder', { method: 'POST', body: JSON.stringify({ target: 'profile', profileId: prof.id }) }).catch(() => {}) },
      { label: L('🧹  Очистить архивы downloads', '🧹  Clean downloads Cache'), disabled: !isCustom, fn: () => cleanProfileDownloads(prof) },
      { sep: true },
      { label: L('🗑  Удалить профиль и файлы...', '🗑  Delete Profile & Files...'), danger: true, fn: () => openDeleteProfileModal(prof, isCustom ? 'full' : 'close') }
    ];

    m.innerHTML = `<div class="tab-ctx-head">${escHtml(prof.gameTag || 'VFS')} • ${escHtml(profLabel(prof))}</div>`;
    items.forEach(it => {
      if (it.sep) {
        const sep = document.createElement('div');
        sep.className = 'tab-ctx-sep';
        m.appendChild(sep);
        return;
      }
      const b = document.createElement('button');
      b.className = 'tab-ctx-item' + (it.danger ? ' danger' : '');
      b.textContent = it.label;
      if (it.disabled) b.disabled = true;
      b.onclick = () => { closeTabContextMenu(); it.fn(); };
      m.appendChild(b);
    });

    m.classList.remove('hidden');
    const mw = m.offsetWidth || 260;
    const mh = m.offsetHeight || 280;
    const left = Math.min(clientX, window.innerWidth - mw - 10);
    const top  = Math.min(clientY, window.innerHeight - mh - 10);
    m.style.left = `${Math.max(8, left)}px`;
    m.style.top  = `${Math.max(8, top)}px`;
  }

  document.addEventListener('click', (e) => {
    const m = document.getElementById('tabContextMenu');
    if (m && !m.classList.contains('hidden') && !e.target.closest('#tabContextMenu')) {
      closeTabContextMenu();
    }
  });
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') {
      closeTabContextMenu();
      if (pmOpen) closeProfileManager();
    }
  });

  // ---- PROFILE LIST LOADING & BROWSER-GRADE TAB BAR RENDERING ----
  async function loadProfiles(forceActivateId = '') {
    const data = await api('/api/profiles');
    state.allProfiles = data.profiles || [];

    // If a freshly created/cloned profile is requested, ensure it is NOT in closedTabs
    if (forceActivateId) {
      const closed = getClosedTabs();
      if (closed.includes(forceActivateId)) {
        saveClosedTabs(closed.filter(x => x !== forceActivateId));
      }
    }
    syncVisibleProfilesFromAll();

    let savedPid = '';
    try { savedPid = localStorage.getItem('stratum_last_profile') || ''; } catch (_) {}
    if (forceActivateId && state.profiles.some(p => p.id === forceActivateId)) {
      state.activeProfileId = forceActivateId;
    } else if (state.profiles.length && !state.profiles.some(p => p.id === state.activeProfileId)) {
      if (savedPid && state.profiles.some(p => p.id === savedPid)) {
        state.activeProfileId = savedPid;
      } else {
        state.activeProfileId = state.profiles[0].id;
      }
    }
    saveLastProfile(state.activeProfileId);
    renderProfileTabs();
    renderGameRail();
    syncTranslationsHeader();
    if (pmOpen) renderProfileManagerList();
    await loadLayers(false);
  }

  function updateTabScrollButtons() {
    const strip = document.getElementById('profileStrip');
    const bL = document.getElementById('tabsScrollLeft');
    const bR = document.getElementById('tabsScrollRight');
    if (!strip || !bL || !bR) return;
    const overflow = strip.scrollWidth > strip.clientWidth + 4;
    bL.classList.toggle('hidden', !overflow || strip.scrollLeft <= 2);
    bR.classList.toggle('hidden', !overflow || strip.scrollLeft + strip.clientWidth >= strip.scrollWidth - 2);
  }

  const btnScrL = document.getElementById('tabsScrollLeft');
  const btnScrR = document.getElementById('tabsScrollRight');
  if (btnScrL) btnScrL.onclick = () => {
    const strip = document.getElementById('profileStrip');
    if (strip) strip.scrollBy({ left: -220, behavior: 'smooth' });
  };
  if (btnScrR) btnScrR.onclick = () => {
    const strip = document.getElementById('profileStrip');
    if (strip) strip.scrollBy({ left: 220, behavior: 'smooth' });
  };
  window.addEventListener('resize', updateTabScrollButtons);

  function renderProfileTabs() {
    const strip = document.getElementById('profileStrip');
    strip.innerHTML = '';
    strip.onwheel = (ev) => {
      if (Math.abs(ev.deltaY) > 0) {
        strip.scrollLeft += ev.deltaY;
        updateTabScrollButtons();
        ev.preventDefault();
      }
    };
    strip.onscroll = updateTabScrollButtons;

    const totalAll = (state.allProfiles || state.profiles).length;
    const hiddenCount = Math.max(0, totalAll - state.profiles.length);
    const cntEl = document.getElementById('tabsMgrCount');
    const hidEl = document.getElementById('tabsMgrHidden');
    if (cntEl) cntEl.textContent = String(state.profiles.length);
    if (hidEl) {
      hidEl.textContent = `+${hiddenCount}`;
      hidEl.classList.toggle('hidden', hiddenCount <= 0);
    }

    let activeEl = null;
    const canClose = state.profiles.length > 1;
    const closeTip = L('Закрыть вкладку (файлы сохранятся • ПКМ для удаления)', 'Close tab (files preserved • Right-click for Delete)');
    state.profiles.forEach(p => {
      const btn = document.createElement('button');
      const isAct = (p.id === state.activeProfileId);
      const label = profLabel(p);
      btn.className = 'profile-tab' + (isAct ? ' active' : '');
      btn.dataset.engine = p.engineId || '';
      btn.dataset.profileId = p.id;
      btn.title = `${label}\n${p.gameName || p.gameTag} (${p.slug || p.id})\n${L('ПКМ — переименовать, клонировать, очистить или удалить', 'Right-click — rename, clone, clean or delete')}`;
      btn.innerHTML = `
        ${p.isRunning ? '<span class="profile-tab-run-dot" title="Игра запущена"></span>' : ''}
        <span class="profile-tag">${escHtml(p.gameTag)}</span>
        <span class="profile-tab-label">${escHtml(label)}</span>
        ${canClose ? `<span class="profile-tab-del" title="${escHtml(closeTip)}">✕</span>` : ''}
      `;
      btn.onclick = (e) => {
        if (e.target && e.target.closest('.profile-tab-del')) return;
        switchToProfile(p.id, false);
      };
      btn.onauxclick = (e) => {
        if (e.button === 1 && canClose) {
          e.preventDefault();
          closeTabNonDestructive(p);
        }
      };
      btn.oncontextmenu = (e) => {
        e.preventDefault();
        openTabContextMenu(p, e.clientX, e.clientY);
      };
      const delEl = btn.querySelector('.profile-tab-del');
      if (delEl) {
        delEl.onclick = (e) => {
          e.stopPropagation();
          closeTabNonDestructive(p);
        };
      }
      strip.appendChild(btn);
      if (isAct) activeEl = btn;
    });
    if (activeEl) {
      setTimeout(() => {
        activeEl.scrollIntoView({ inline: 'nearest', block: 'nearest' });
        updateTabScrollButtons();
      }, 25);
    } else {
      setTimeout(updateTabScrollButtons, 25);
    }
    if (typeof renderPlayerPacksDeck === 'function') renderPlayerPacksDeck();
  }

  function currentScriptExtenderLabel() {
    const prof = (state.profiles || []).find(p => p.id === state.activeProfileId);
    const eid = (prof && prof.engineId) || (state.layerData && state.layerData.engineId) || '';
    const map = {
      fallout4: 'F4SE',
      skyrimse: 'SKSE64',
      starfield: 'SFSE',
      falloutnv: 'xNVSE',
      cyberpunk2077: 'RED4ext',
      oblivionremastered: 'OBSE64',
      bg3: 'BG3SE',
      baldursgate3: 'BG3SE',
      bannerlord: 'BLSE',
      stardewvalley: 'SMAPI',
      witcher3: 'Script',
      stalker2: 'UE4SS',
      eldenring: 'ModEngine',
      kcd2: 'KCD2',
      kingdomcomedeliverance2: 'KCD2',
      hogwartslegacy: 'UE4SS',
      palworld: 'UE4SS',
      valheim: 'BepInEx'
    };
    return map[eid] || 'DLL';
  }

  function updateDynamicSummaryLabels() {
    const d = state.layerData;
    if (!d) return;
    if (typeof d.cleanTestMode === 'boolean') state.cleanTestMode = d.cleanTestMode;
    syncCleanTestUI();

    const seName = currentScriptExtenderLabel();
    const plateF4seTag = document.querySelector('.vfs-plate.plate-2 .plate-tag');
    if (plateF4seTag) plateF4seTag.textContent = t('vfs.plate.f4se').replace(/F4SE/g, seName);
    const telF4seLbl = document.querySelector('[data-i18n="launch.tel.f4se"]');
    if (telF4seLbl) telF4seLbl.textContent = t('launch.tel.f4se').replace(/F4SE/g, seName);
    const kpiF4seLbl = document.querySelector('[data-i18n="player.kpi.f4se"]');
    if (kpiF4seLbl) kpiF4seLbl.textContent = t('player.kpi.f4se').replace(/F4SE/g, seName);
    const filterF4seBtn = document.querySelector('.filter-pill[data-filter="f4se"]');
    if (filterF4seBtn) filterF4seBtn.textContent = seName;

    const rbBanner = document.getElementById('forkRebuildBanner');
    if (rbBanner) {
      if (d.forkRebuildNeeded) {
        document.getElementById('forkRebuildText').textContent = t('fork.rebuild.banner', {
          from: d.forkRebuildFrom || 'v1',
          to: d.forkRebuildTo || 'v2',
          files: d.forkOverwriteFiles || 0
        });
        rbBanner.classList.remove('hidden');
      } else {
        rbBanner.classList.add('hidden');
      }
    }
    const curProf = (state.allProfiles || state.profiles || []).find(p => p.id === state.activeProfileId);
    const niceName = (curProf && profLabel(curProf)) || d.profileName;
    document.getElementById('playerPackTitle').textContent = niceName;
    const renBtn = document.getElementById('playerRenameBtn');
    if (renBtn) {
      const canRen = Boolean(curProf && curProf.id && curProf.id.startsWith('custom-') && !curProf.isBuiltIn);
      renBtn.classList.toggle('hidden', !canRen);
      renBtn.onclick = canRen ? () => openRenameProfileModal(curProf) : null;
    }
    const engPill = document.getElementById('playerEnginePill');
    const slugPill = document.getElementById('playerSlugPill');
    if (engPill) engPill.textContent = (curProf && curProf.gameName) ? `${curProf.gameTag || d.gameTag || 'VFS'} • ${curProf.gameName}` : (d.gameTag || 'VFS');
    if (slugPill) slugPill.textContent = (curProf && curProf.slug) ? curProf.slug : (state.activeProfileId || '');

    // Engine-aware dynamic Home screen description
    const descEl = document.getElementById('playerDescText');
    if (descEl) {
      const eid = (curProf && curProf.engineId) || d.engineId || '';
      const engDescsRu = {
        fallout4: 'Ваша базовая папка <strong>Fallout 4</strong> в Steam остаётся на 100% чистой. <strong>F4SE-плагины</strong>, ENB, текстуры, конфиги и сохранения виртуально проецируются в память через <code>StratumVFS v2</code>.',
        skyrimse: 'Ваша базовая папка <strong>Skyrim Special Edition</strong> остаётся на 100% чистой. <strong>SKSE64-плагины</strong>, Address Library, Community Shaders/ENB и сохранения изолированы через <code>StratumVFS v2</code>.',
        cyberpunk2077: 'Ваша базовая папка <strong>Cyberpunk 2077</strong> остаётся на 100% чистой. <strong>RED4ext</strong>, CET, ArchiveXL, TweakXL и компиляция <strong>REDScript</strong> полностью изолированы в <code>StratumVFS v2</code>.',
        bannerlord: 'Ваша базовая папка <strong>Mount &amp; Blade II: Bannerlord</strong> остаётся на 100% чистой. Модули <code>SubModule.xml</code>, <strong>Harmony/BLSE</strong> и <code>LauncherData.xml</code> изолированы через <code>StratumVFS v2</code>.',
        bg3: 'Ваша базовая папка <strong>Baldur’s Gate 3</strong> остаётся на 100% чистой. PAK-моды, <strong>BG3SE</strong> и <code>modsettings.lsx</code> изолированы в <code>StratumVFS v2</code>.'
      };
      const engDescsEn = {
        fallout4: 'Your Steam <strong>Fallout 4</strong> folder stays 100% spotless. <strong>F4SE plugins</strong>, ENB, configs and saves are virtually projected in memory via <code>StratumVFS v2</code>.',
        skyrimse: 'Your Steam <strong>Skyrim Special Edition</strong> folder stays 100% spotless. <strong>SKSE64 plugins</strong>, Address Library, shaders and saves are isolated via <code>StratumVFS v2</code>.',
        cyberpunk2077: 'Your Steam <strong>Cyberpunk 2077</strong> folder stays 100% spotless. <strong>RED4ext</strong>, CET, ArchiveXL, TweakXL and <strong>REDScript</strong> compilation run isolated in <code>StratumVFS v2</code>.',
        bannerlord: 'Your Steam <strong>Mount &amp; Blade II: Bannerlord</strong> folder stays 100% spotless. <code>SubModule.xml</code> modules, <strong>Harmony/BLSE</strong> and <code>LauncherData.xml</code> are isolated via <code>StratumVFS v2</code>.',
        bg3: 'Your Steam <strong>Baldur’s Gate 3</strong> folder stays 100% spotless. PAK mods, <strong>BG3SE</strong> and <code>modsettings.lsx</code> are isolated via <code>StratumVFS v2</code>.'
      };
      const table = isRuUi() ? engDescsRu : engDescsEn;
      if (table[eid]) {
        descEl.innerHTML = table[eid];
      } else {
        descEl.innerHTML = isRuUi()
          ? `Ваша базовая папка <strong>${escHtml((curProf && curProf.gameName) || 'игры')}</strong> остаётся на 100% чистой. Все моды, плагины, конфиги и сохранения изолированы через <code>StratumVFS v2</code>.`
          : `Your base <strong>${escHtml((curProf && curProf.gameName) || 'game')}</strong> folder stays 100% clean. All mods, plugins, configs and saves are isolated via <code>StratumVFS v2</code>.`;
      }
    }

    document.getElementById('kpiMods').textContent  = `${d.activeMods} / ${d.totalMods}`;
    document.getElementById('kpiFiles').textContent = formatNumber(d.totalFiles);
    document.getElementById('kpiF4se').textContent  = d.f4seDllCount;
    document.getElementById('kpiSize').textContent  = formatBytes(d.totalBytes);
    document.getElementById('sidebarQuickStat').textContent = t('sidebar.strataCount', { count: d.activeMods });

    // Update human-friendly game path strip & live sidebar summary
    const gpVal = document.getElementById('playerGamePathVal');
    const gpBar = document.getElementById('playerGamePathBar');
    const emptyWel = document.getElementById('playerEmptyWelcome');
    const hasProfiles = (state.profiles && state.profiles.length > 0);
    if (emptyWel) emptyWel.classList.toggle('hidden', hasProfiles);
    if (gpBar) gpBar.classList.toggle('hidden', !hasProfiles);
    if (gpVal) {
      const gDir = (curProf && curProf.gameDir) || (state.systemInfo && state.systemInfo.activeGameDir) || '';
      gpVal.textContent = gDir || L('Папка игры не указана — нажми «Сменить папку»', 'Game folder not set — click "Change Folder"');
      gpVal.title = gDir;
    }
    state.lastActiveModsCount = d.activeMods;
    state.lastTotalModsCount  = d.totalMods;
    if (typeof updateSidebarLiveSummary === 'function') updateSidebarLiveSummary();

    const searchEl = document.getElementById('modSearch');
    if (searchEl) {
      if (state.archSubTab === 'plugins') {
        const pCnt = (state.loadOrderData && Array.isArray(state.loadOrderData.entries)) ? state.loadOrderData.entries.length : 0;
        searchEl.setAttribute('placeholder', t('plugins.searchPlaceholder', { count: pCnt }));
      } else {
        searchEl.setAttribute('placeholder', t('arch.searchPlaceholder', { count: d.totalMods }));
      }
    }
    if (state.activeSlice) {
      document.getElementById('activeSliceLabel').textContent = t(`slice.${state.activeSlice}`);
    }

    document.getElementById('telIndexed').textContent   = formatNumber(d.totalFiles);
    document.getElementById('telScanMs').textContent    = `${d.scanMs} ms`;
    document.getElementById('telConflicts').textContent = formatNumber(d.totalConflicts);
    document.getElementById('telF4se').textContent      = d.f4seDllCount;
    const engEl = document.getElementById('telEngine');
    if (engEl) engEl.textContent = `${d.gameTag || 'VFS'} • VFS v2`;
    syncGameRailActive();

    const sc = d.stratumFileCounts || {};
    document.getElementById('cnt-fork').textContent      = formatNumber(d.forkModCount || 0);
    document.getElementById('cnt-overrides').textContent = formatNumber(sc.overrides || 0);
    document.getElementById('cnt-f4se').textContent      = formatNumber(sc.f4se || 0);
    document.getElementById('cnt-scripts').textContent   = formatNumber(sc.scripts || 0);
    document.getElementById('cnt-textures').textContent  = formatNumber((sc.textures || 0) + (sc.meshes || 0));
    document.getElementById('cnt-plugins').textContent   = formatNumber((sc.plugins || 0) + (sc.base || 0));

    const forkBannerText = document.getElementById('playerForkText');
    if (forkBannerText) {
      forkBannerText.textContent = (d.forkModCount > 0)
        ? t('fork.player.statusActive', { mods: d.forkActiveCount, files: d.forkOverrideFiles || 0 })
        : t('fork.player.statusEmpty');
    }

    if (typeof applyGameTheme === 'function') {
      const activeEid = (curProf && curProf.engineId) || d.engineId || '';
      applyGameTheme(activeEid);
    }
    if (typeof syncHeroCoverForActiveProfile === 'function') syncHeroCoverForActiveProfile();
    if (typeof renderPlayerPacksDeck === 'function') renderPlayerPacksDeck();
  }

  // ---- PRE-FLIGHT GAME VERSION & SCRIPT EXTENDER GUARD ----
  async function loadPreflight() {
    const box = document.getElementById('playerRuntimeBanner');
    const ic  = document.getElementById('playerRuntimeIc');
    const ttl = document.getElementById('playerRuntimeTitle');
    const det = document.getElementById('playerRuntimeDetail');
    const btn = document.getElementById('playerRuntimeFixBtn');
    if (!box || !state.activeProfileId) return;
    try {
      const pf = await api(`/api/profile/preflight?profile=${encodeURIComponent(state.activeProfileId)}`);
      state.lastPreflight = pf;
      if (!pf || !pf.engineId) { box.classList.add('hidden'); return; }
      box.classList.remove('hidden', 'warn', 'err');
      btn.classList.add('hidden');
      btn.onclick = null;
      btn.disabled = false;

      const issues = Array.isArray(pf.issues) ? pf.issues : [];
      const errIssue = issues.find(x => x.severity === 'error');
      const warnIssue = issues.find(x => x.severity === 'warning');
      const primary = errIssue || warnIssue || null;

      function localizePreflightIssue(pfObj, iss) {
        const c = iss.code || '';
        const se = pfObj.seName || 'SE';
        const gv = pfObj.gameVersion || '?';
        const sev = pfObj.seTargetGameVersion || '?';
        const seWhere = (pfObj.seLocation === 'vfs_layer')
          ? t('preflight.loc.vfs')
          : t('preflight.loc.gameRoot');
        if (c === 'GAME_DIR_MISSING') {
          return {
            title: t('preflight.gameMissing.title'),
            detail: t('preflight.gameMissing.detail', { game: pfObj.engineId || '' })
          };
        }
        if (c === 'SE_MISSING') {
          return {
            title: t('preflight.seMissing.title', { se }),
            detail: t('preflight.seMissing.detail', { count: pfObj.sePluginCount || 0, se, gameVer: gv })
          };
        }
        if (c === 'SE_OPTIONAL' || c === 'SE_OPTIONAL_MISSING') {
          return {
            title: t('preflight.seOptional.title', { se }),
            detail: t('preflight.seOptional.detail', { se, gameVer: gv })
          };
        }
        if (c === 'SE_VERSION_MISMATCH') {
          return {
            title: t('preflight.seMismatch.title', { se }),
            detail: t('preflight.seMismatch.detail', { se, where: seWhere, seVer: sev, gameVer: gv })
          };
        }
        if (c === 'GAME_VERSION_MISMATCH') {
          return {
            title: t('preflight.gameMismatch.title'),
            detail: t('preflight.gameMismatch.detail', { gameVer: gv, expected: pfObj.addressLibVersion || pfObj.collectionGameVersion || '?' })
          };
        }
        if (c === 'ADDRLIB_MISSING') {
          return {
            title: t('preflight.addrLib.title'),
            detail: t('preflight.addrLib.detail', { count: pfObj.sePluginCount || 0, se })
          };
        }
        if (c === 'BANNERLORD_DLLS_BLOCKED') {
          return {
            title: t('preflight.dllBlocked.title', { count: pfObj.bannerlordBlockedDllCount || 0 }),
            detail: t('preflight.dllBlocked.detail')
          };
        }
        return { title: iss.title || t('preflight.genericTitle'), detail: iss.detail || '' };
      }

      // Show real detected .exe version in the profile game path & pill so user always sees the truth!
      const engPillLive = document.getElementById('playerEnginePill');
      if (engPillLive && pf.gameVersion) {
        const curP = (state.allProfiles || state.profiles || []).find(p => p.id === state.activeProfileId);
        const tag = (curP && curP.gameTag) || (pf.engineId || 'VFS').toUpperCase();
        const gnm = (curP && curP.gameName) || pf.engineId || '';
        engPillLive.textContent = `${tag} • ${gnm} • v${pf.gameVersion}`;
      }

      if (primary) {
        const locIss = localizePreflightIssue(pf, primary);
        box.classList.add(errIssue ? 'err' : 'warn');
        ic.textContent = errIssue ? '⚠' : '!';
        ttl.textContent = locIss.title;
        det.textContent = locIss.detail;
        if (primary.action === 'install_se' && pf.canAutoInstallSe) {
          const btnLabel = pf.gameVersion
            ? t('preflight.btnInstallSeVer', { se: pf.seName, ver: pf.gameVersion })
            : t('preflight.btnInstallSe', { se: pf.seName });
          btn.textContent = btnLabel;
          btn.classList.remove('hidden');
          btn.onclick = async () => {
            btn.disabled = true;
            btn.textContent = t('preflight.btnInstallingSe', { se: pf.seName });
            try {
              const r = await api('/api/profile/install-se', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ profileId: state.activeProfileId, installToGameRoot: false })
              });
              showToast(r.ok ? t('preflight.toastSeOk', { se: pf.seName, ver: pf.gameVersion || '' }) : (r.error || r.message || t('preflight.toastSeFail')));
              if (r.ok) {
                await loadLayers(true);
              } else {
                btn.disabled = false;
                btn.textContent = btnLabel;
              }
            } catch (_) {
              showToast(L(`Ошибка установки ${pf.seName}`, `Failed to install ${pf.seName}`));
              btn.disabled = false;
              btn.textContent = L(`⚡ Установить ${pf.seName}`, `⚡ Install ${pf.seName}`);
            }
          };
        } else if (primary.action === 'unblock_dlls') {
          btn.textContent = L(`🔓 Разблокировать DLL (${pf.bannerlordBlockedDllCount || 0})`, `🔓 Unblock DLLs (${pf.bannerlordBlockedDllCount || 0})`);
          btn.classList.remove('hidden');
          btn.onclick = async () => {
            btn.disabled = true;
            try {
              const r = await api('/api/profile/unblock-dlls', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ profileId: state.activeProfileId })
              });
              showToast(L(`Разблокировано DLL: ${r.unblockedCount || 0}`, `Unblocked DLLs: ${r.unblockedCount || 0}`));
              await loadPreflight();
            } catch (_) {
              btn.disabled = false;
            }
          };
        }
      } else {
        ic.textContent = '✓';
        const verStr = pf.gameVersion ? `v${pf.gameVersion}` : '';
        const storeStr = pf.storefront ? ` (${pf.storefront})` : '';
        const seStr = pf.seLocation === 'vfs_layer'
          ? L(`${pf.seName}${pf.seVersion ? ' ' + pf.seVersion : ''} [VFS • чистый Steam]`, `${pf.seName}${pf.seVersion ? ' ' + pf.seVersion : ''} [VFS • Clean Steam]`)
          : (pf.seLocation === 'game_root'
            ? L(`${pf.seName}${pf.seVersion ? ' ' + pf.seVersion : ''} готов`, `${pf.seName}${pf.seVersion ? ' ' + pf.seVersion : ''} ready`)
            : (pf.seName ? L(`${pf.seName}: не требуется`, `${pf.seName}: not required`) : L('Готово', 'Ready')));
        ttl.textContent = L(`Совместимость проверена: ${verStr}${storeStr} • ${seStr}`, `Pre-flight verified: ${verStr}${storeStr} • ${seStr}`);
        det.textContent = pf.sePluginCount > 0
          ? L(`Нативных модулей ${pf.seName || 'SE'}: ${pf.sePluginCount} • Версия движка совпадает, можно запускать.`, `Native ${pf.seName || 'SE'} plugins: ${pf.sePluginCount} • Engine version matches, ready to launch.`)
          : L('Профиль готов к изолированному запуску через StratumVFS.', 'Profile is ready for isolated launch via StratumVFS.');
        // Offer optional 1-click SE install even when no DLL plugins are mounted yet
        if (pf.seLocation === 'missing' && pf.canAutoInstallSe) {
          btn.textContent = L(`⚡ Установить ${pf.seName}`, `⚡ Install ${pf.seName}`);
          btn.classList.remove('hidden');
          btn.onclick = async () => {
            btn.disabled = true;
            btn.textContent = L(`⏳ Установка ${pf.seName}...`, `⏳ Installing ${pf.seName}...`);
            try {
              const r = await api('/api/profile/install-se', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ profileId: state.activeProfileId, installToGameRoot: false })
              });
              showToast(r.ok ? L(`${pf.seName} установлен`, `${pf.seName} installed`) : (r.error || L('Ошибка', 'Error')));
              if (r.ok) await loadLayers(true);
              else { btn.disabled = false; btn.textContent = L(`⚡ Установить ${pf.seName}`, `⚡ Install ${pf.seName}`); }
            } catch (_) {
              btn.disabled = false;
              btn.textContent = L(`⚡ Установить ${pf.seName}`, `⚡ Install ${pf.seName}`);
            }
          };
        }
      }
    } catch (_) {
      box.classList.add('hidden');
    }
  }

  // ---- PRE-FLIGHT ENGINE DOCTOR (4-MODULE VFS AUTO-HEALER + TURBO ARCHIVE COMPILER + WIN11 DEV DRIVE) ----
  let turboPollTimer = null;
  async function loadEngineDoctor() {
    const pBar = document.getElementById('playerDoctorBar');
    const aBar = document.getElementById('archDoctorBar');
    if (!state.activeProfileId) return;
    const reqPid = state.activeProfileId;
    try {
      const lim = await api(`/api/doctor/limits?profileId=${encodeURIComponent(reqPid)}`);
      if (state.activeProfileId !== reqPid) return;
      state.lastDoctorLimits = lim;
      const sp = lim && lim.storagePerf ? lim.storagePerf : null;
      const ta = lim && lim.turboArchive ? lim.turboArchive : null;
      const tj = lim && lim.turboJob ? lim.turboJob : null;
      const showDevDrivePill = Boolean(sp && sp.supportsDevDrive);
      if (!lim || (!lim.applicable && !showDevDrivePill)) {
        if (pBar) pBar.classList.add('hidden');
        if (aBar) aBar.classList.add('hidden');
        return;
      }

      const fullOver = lim.applicable && lim.fullPlugins > lim.fullPluginLimit;
      const fullWarn = lim.applicable && !fullOver && lim.fullPlugins >= 245;
      const mainOverRaw = lim.applicable && lim.isBa2Engine && lim.ba2MainCount > lim.ba2MainLimit;
      const texOverRaw  = lim.applicable && lim.isBa2Engine && lim.ba2TexCount > lim.ba2TexLimit;
      const ba2Danger   = (mainOverRaw || texOverRaw) && !lim.hasNativeBa2Unlocker;
      const ba2Warn     = !ba2Danger && lim.applicable && lim.isBa2Engine && !lim.hasNativeBa2Unlocker &&
                          (lim.ba2MainCount > 245 || lim.ba2TexCount > 245);

      const barTone = (fullOver || ba2Danger) ? 'danger' : ((fullWarn || ba2Warn || (ta && ta.active && ta.stale)) ? 'warn' : '');

      const fmtCountK = (n) => n >= 1000 ? `${(n / 1000).toFixed(1)}k` : String(n);
      const fmtGb = (b) => `${(Number(b || 0) / (1024 * 1024 * 1024)).toFixed(1)} GB`;

      const renderInto = (el, isCompact) => {
        if (!el) return;
        el.className = `engine-doctor-bar${isCompact ? ' compact' : ''}${barTone ? ' ' + barTone : ''}`;
        const pills = [];
        if (lim.applicable) {
          const fullCls = fullOver ? 'over' : (fullWarn ? 'warn' : 'ok');
          pills.push(`<span class="doc-pill ${fullCls}" title="${L('Активные полные ESM/ESP слоты (потолок движка 254)', 'Active Full ESM/ESP slots (engine ceiling 254)')}"><span class="doc-lbl">Full ESP:</span> ${lim.fullPlugins}/${lim.fullPluginLimit}</span>`);
          pills.push(`<span class="doc-pill ok" title="${L('Лёгкие ESL / 0x0200 плагины (лимит 4096)', 'Light ESL / 0x0200 plugins (limit 4096)')}"><span class="doc-lbl">ESL:</span> ${lim.lightPlugins}/${lim.lightPluginLimit}</span>`);

          if (lim.isBa2Engine) {
            const mCls = mainOverRaw ? (lim.hasNativeBa2Unlocker ? 'unlocker' : 'over') : (lim.ba2MainCount > 245 && !lim.hasNativeBa2Unlocker ? 'warn' : 'ok');
            const tCls = texOverRaw  ? (lim.hasNativeBa2Unlocker ? 'unlocker' : 'over') : (lim.ba2TexCount > 245 && !lim.hasNativeBa2Unlocker ? 'warn' : 'ok');
            pills.push(`<span class="doc-pill ${mCls}" title="${L('Активные BTDX GNRL Main.ba2 архивы', 'Active BTDX GNRL Main.ba2 archives')}"><span class="doc-lbl">Main BA2:</span> ${lim.ba2MainCount}/${lim.ba2MainLimit}</span>`);
            pills.push(`<span class="doc-pill ${tCls}" title="${L('Активные BTDX DX10 Textures.ba2 архивы', 'Active BTDX DX10 Textures.ba2 archives')}"><span class="doc-lbl">Tex BA2:</span> ${lim.ba2TexCount}/${lim.ba2TexLimit}</span>`);
            if (lim.hasNativeBa2Unlocker && lim.nativeUnlockerName) {
              pills.push(`<span class="doc-pill unlocker" title="${L('Обнаружен F4SE-анлокер лимита BA2', 'Native F4SE BA2 limit unlocker active')}">⚡ ${escHtml(lim.nativeUnlockerName)} ✓</span>`);
            }
          } else if (lim.bsaCount > 0) {
            pills.push(`<span class="doc-pill ok"><span class="doc-lbl">BSA:</span> ${lim.bsaCount}</span>`);
          }

          if (lim.hiddenBa2Count > 0) {
            pills.push(`<span class="doc-pill vfs-hid" title="${L('Мелкие/склеенные .ba2 виртуально скрыты от игры через StratumVFS (оригиналы модов не тронуты)', 'Offloaded/merged .ba2 archives virtually hidden via StratumVFS (source mods untouched)')}">VFS: −${lim.hiddenBa2Count} BA2</span>`);
          }
          pills.push(`<span class="doc-pill ok" title="${L('StratumVFS_x64.dll автоматически поднимает лимит открытых файлов CRT с 512 до 8192', 'StratumVFS_x64.dll automatically raises Windows CRT file descriptor limit from 512 to 8192')}">MaxStdIO: 8192 ✓</span>`);
        }

        // Solution 1: Non-destructive Turbo Archive Compiler status pill (Fallout 4 BA2 / Skyrim SE BSA v105)
        const turboApplicable = Boolean(ta && ta.applicable);
        const turboRunning = Boolean(tj && tj.running);
        if (turboApplicable && turboRunning) {
          const pct = tj.total > 0 ? Math.min(99, Math.round((tj.done * 100) / tj.total)) : 0;
          pills.push(`<span class="doc-pill warn" title="${L('Неразрушающая компиляция loose-ассетов в родные архивы без отключения антивируса', 'Non-destructive compilation of loose assets into native archives with full AV protection')}">⏳ Turbo: ${tj.total > 0 ? `${fmtCountK(tj.done)}/${fmtCountK(tj.total)} (${pct}%)` : escHtml(tj.phase || 'scanning')}</span>`);
        } else if (turboApplicable && ta.active) {
          const extLbl = ta.engineId === 'fallout4' ? 'BA2' : 'BSA';
          const tCls = ta.stale ? 'warn' : 'unlocker';
          const tip = ta.stale
            ? L('Состав модов изменился — пересоберите Turbo-архивы для синхронизации (оригиналы модов не изменены)', 'Mod list changed — rebuild Turbo archives to sync (source mods untouched)')
            : L(`Неразрушающий Turbo-кэш: ${ta.packedFiles} loose-файлов упаковано в ${ta.archivesCreated} ${extLbl} (${fmtGb(ta.packedBytes)}). Защита ПК активна на 100%, оригиналы модов не тронуты.`,
                `Non-destructive Turbo cache: ${ta.packedFiles} loose files compiled into ${ta.archivesCreated} ${extLbl} (${fmtGb(ta.packedBytes)}). Full AV protection active, source mods untouched.`);
          pills.push(`<span class="doc-pill ${tCls}" title="${escHtml(tip)}">⚡ Turbo: ${fmtCountK(ta.packedFiles)} → ${ta.archivesCreated} ${extLbl}${ta.stale ? ' ⚠' : ' ✓'}</span>`);
        }

        // Solution 2: Official Windows 11 Dev Drive (ReFS Asynchronous Performance Mode — ZERO AV exclusions!)
        if (showDevDrivePill) {
          if (sp.isDevDrive) {
            pills.push(`<span class="doc-pill unlocker" title="${L('Официальный Microsoft Dev Drive (ReFS): Защитник Windows работает на 100% без исключений, в асинхронном Performance Mode!', 'Official Microsoft Dev Drive (ReFS): Windows Defender stays 100% active with zero exclusions in asynchronous Performance Mode!')}">🛡️ Dev Drive (ReFS) ✓</span>`);
          } else {
            const avail = Array.isArray(sp.availableDevDrives) && sp.availableDevDrives.length > 0 ? sp.availableDevDrives[0] : null;
            const dTip = avail
              ? L(`Обнаружен готовый Windows 11 Dev Drive (${avail.rootPath}, свободно ${fmtGb(avail.freeBytes)}). Перенос рабочей папки туда включает асинхронный Performance Mode Защитника без исключений!`,
                  `Windows 11 Dev Drive detected (${avail.rootPath}, ${fmtGb(avail.freeBytes)} free). Moving workspace there enables Defender Async Performance Mode with zero exclusions!`)
              : L(`Том ${sp.targetRoot} использует ${sp.fileSystem}. На Windows 11 официальный Dev Drive (ReFS) ускоряет загрузку 100k+ файлов модов БЕЗ добавления исключений антивируса (нажмите, чтобы открыть «Диски и тома» Windows).`,
                  `Volume ${sp.targetRoot} uses ${sp.fileSystem}. On Windows 11, an official Dev Drive (ReFS) accelerates 100k+ mod files WITHOUT antivirus exclusions (click to open Windows Disks & Volumes).`);
            pills.push(`<button class="doc-link-btn" data-doc-devdrive="1" title="${escHtml(dTip)}">${avail ? `🛡️ Dev Drive (${escHtml(avail.rootPath)}) ↗` : `💿 ${escHtml(sp.fileSystem || 'NTFS')} → Dev Drive ↗`}</button>`);
          }
        }

        const showNexusHints = lim.applicable && lim.engineId === 'fallout4' && !lim.hasNativeBa2Unlocker && (lim.ba2MainCount > 245 || lim.ba2TexCount > 245);
        const canFixBtn = Boolean(lim.applicable && lim.canDoctorFix);

        const turboActionHtml = turboApplicable && !turboRunning ? (
          ta.active
            ? `${ta.stale ? `<button class="action-btn amber small" data-doc-turbo="build" title="${L('Пересобрать Turbo-архивы под текущий порядок модов', 'Rebuild Turbo archives for current mod order')}">↻ ${L('Пересобрать Turbo', 'Rebuild Turbo')}</button>` : ''}
               <button class="action-btn ghost small" data-doc-turbo="clear" title="${L('Удалить временный Turbo-кэш и вернуть loose-файлы (оригиналы модов не менялись)', 'Remove Turbo cache and restore loose files (source mods untouched)')}">↺ ${L('Сбросить Turbo', 'Clear Turbo')}</button>`
            : `<button class="action-btn emerald small" data-doc-turbo="build" title="${L('Неразрушающая упаковка loose-ассетов (.nif/.bgsm/.hkx/.wav/.fuz/.pex) в родные BA2/BSA — ускоряет запуск и игру при 100% активном антивирусе', 'Non-destructively compile loose static assets into native BA2/BSA — speeds up boot and gameplay with 100% active antivirus')}">⚡ ${L('Turbo Pack', 'Turbo Pack')} (${ta.engineId === 'fallout4' ? 'BA2' : 'BSA'})</button>`
        ) : '';

        el.innerHTML = `
          <div class="doc-left">
            <span class="doc-badge-title">🩺 ENGINE DOCTOR</span>
            ${pills.join('')}
          </div>
          <div class="doc-actions">
            ${showNexusHints ? `
              <button class="doc-link-btn" data-doc-nexus="https://www.nexusmods.com/fallout4/mods/84214" title="Открыть Addictol на Nexus Mods">Addictol ↗</button>
              <button class="doc-link-btn" data-doc-nexus="https://www.nexusmods.com/fallout4/mods/109707" title="Открыть Archive Limit Breaker на Nexus Mods">ALB ↗</button>
            ` : ''}
            ${turboActionHtml}
            ${canFixBtn ? `<button class="action-btn ${barTone ? 'amber' : 'emerald'} small" data-doc-act="apply">${t('doctor.btnAutoFix')}</button>` : ''}
            ${lim.hiddenBa2Count > 0 ? `<button class="action-btn ghost small" data-doc-act="reset" title="${t('doctor.btnResetTip')}">${t('doctor.btnResetBa2')}</button>` : ''}
          </div>
        `;

        el.querySelectorAll('[data-doc-nexus]').forEach(b => {
          b.onclick = () => api('/api/system/open-folder', {
            method: 'POST',
            body: JSON.stringify({ target: 'nexus_mod', url: b.getAttribute('data-doc-nexus') })
          }).catch(() => {});
        });

        const devDriveBtn = el.querySelector('[data-doc-devdrive]');
        if (devDriveBtn) {
          devDriveBtn.onclick = async () => {
            showToast(L(
              '🛡️ Открываю «Диски и тома» Windows 11 → «Создать Dev Drive (ReFS)». Защитник Windows останется включён на 100% (без исключений!), в быстром асинхронном режиме.',
              '🛡️ Opening Windows 11 Disks & Volumes → Create Dev Drive (ReFS). Windows Defender stays 100% enabled (no exclusions!) in asynchronous Performance Mode.'
            ));
            await api('/api/system/open-devdrive-settings', { method: 'POST', body: '{}' }).catch(() => {});
          };
        }

        const turboBuildBtn = el.querySelector('[data-doc-turbo="build"]');
        if (turboBuildBtn) {
          turboBuildBtn.onclick = async () => {
            turboBuildBtn.disabled = true;
            turboBuildBtn.textContent = L('⏳ Компиляция...', '⏳ Compiling...');
            showToast(L(
              '⚡ Turbo Archive Compiler: неразрушающая упаковка loose-ассетов в родные архивы (папка mods не изменяется)...',
              '⚡ Turbo Archive Compiler: non-destructively packing loose static assets into native archives (mods untouched)...'
            ));
            try {
              const r = await api('/api/profile/turbo-pack/build', {
                method: 'POST',
                body: JSON.stringify({ profileId: reqPid, includeTextures: false })
              });
              if (r && r.ok) {
                startTurboPoll(reqPid);
                await loadEngineDoctor();
              } else {
                showToast(L(`Ошибка Turbo Pack: ${(r && r.error) || 'unknown'}`, `Turbo Pack error: ${(r && r.error) || 'unknown'}`));
                turboBuildBtn.disabled = false;
              }
            } catch (e) {
              showToast(L(`Ошибка Turbo Pack: ${e.message}`, `Turbo Pack error: ${e.message}`));
              turboBuildBtn.disabled = false;
            }
          };
        }

        const turboClearBtn = el.querySelector('[data-doc-turbo="clear"]');
        if (turboClearBtn) {
          turboClearBtn.onclick = async () => {
            turboClearBtn.disabled = true;
            try {
              const r = await api('/api/profile/turbo-pack/clear', {
                method: 'POST',
                body: JSON.stringify({ profileId: reqPid })
              });
              if (r && r.ok) {
                showToast(L('✓ Turbo-архивы удалены, исходные loose-файлы снова активны', '✓ Turbo archives cleared; original loose files active again'));
                await loadLayers(true);
              }
            } catch (_) {
              turboClearBtn.disabled = false;
            }
          };
        }

        const applyBtn = el.querySelector('[data-doc-act="apply"]');
        if (applyBtn) {
          applyBtn.onclick = async () => {
            applyBtn.disabled = true;
            applyBtn.textContent = L('⏳ Разгрузка VFS...', '⏳ Optimizing VFS...');
            showToast(L('🩺 Engine Doctor: безопасная оптимизация слотов и архивов...', '🩺 Engine Doctor: safely optimizing plugin & archive slots...'));
            try {
              const r = await api('/api/doctor/apply', {
                method: 'POST',
                body: JSON.stringify({ profileId: reqPid, forceBa2Fix: !lim.hasNativeBa2Unlocker })
              });
              if (r && r.ok) {
                showToast(L(
                  `✓ Готово! Разгружено Main BA2: ${r.mainBa2Offloaded || 0} (${r.mainFilesExtracted || 0} файлов), склеено Tex BA2: ${r.texBa2Merged || 0} → ${r.texBatchesCreated || 0} батч(ей), Авто-ESL: ${r.eslFlaggedCount || 0}`,
                  `✓ Done! Offloaded Main BA2: ${r.mainBa2Offloaded || 0}, merged Tex BA2: ${r.texBa2Merged || 0} → ${r.texBatchesCreated || 0} batch(es), Auto-ESL: ${r.eslFlaggedCount || 0}`
                ));
                await loadLayers(true);
              } else {
                showToast(L(`Ошибка Engine Doctor: ${(r && r.error) || 'unknown'}`, `Engine Doctor failed: ${(r && r.error) || 'unknown'}`));
                applyBtn.disabled = false;
                applyBtn.textContent = t('doctor.btnAutoFix');
              }
            } catch (e) {
              showToast(L(`Ошибка Engine Doctor: ${e.message}`, `Engine Doctor error: ${e.message}`));
              applyBtn.disabled = false;
              applyBtn.textContent = t('doctor.btnAutoFix');
            }
          };
        }

        const resetBtn = el.querySelector('[data-doc-act="reset"]');
        if (resetBtn) {
          resetBtn.onclick = async () => {
            resetBtn.disabled = true;
            try {
              const r = await api('/api/doctor/reset', {
                method: 'POST',
                body: JSON.stringify({ profileId: reqPid })
              });
              if (r && r.ok) {
                showToast(L('✓ Виртуальная разгрузка BA2 сброшена, исходные архивы снова активны', '✓ Virtual BA2 offload reset; original archives active again'));
                await loadLayers(true);
              }
            } catch (_) {
              resetBtn.disabled = false;
            }
          };
        }
      };

      renderInto(pBar, false);
      renderInto(aBar, true);
      if (turboRunning) startTurboPoll(reqPid);
    } catch (_) {
      if (pBar) pBar.classList.add('hidden');
      if (aBar) aBar.classList.add('hidden');
    }
  }

  function startTurboPoll(pid) {
    if (turboPollTimer) return;
    turboPollTimer = setInterval(async () => {
      try {
        const st = await api(`/api/profile/turbo-pack?profileId=${encodeURIComponent(pid)}`);
        if (!st || !st.running) {
          clearInterval(turboPollTimer);
          turboPollTimer = null;
          if (st && st.lastOk) {
            const gb = (Number(st.lastBytesWritten || 0) / (1024 * 1024 * 1024)).toFixed(1);
            showToast(L(
              `⚡ Turbo Pack готов! Упаковано ${st.lastPackedFiles || 0} файлов → ${st.lastArchivesCreated || 0} архив(ов) (${gb} GB) за ${(st.lastElapsedSec || 0).toFixed(1)} с`,
              `⚡ Turbo Pack complete! Compiled ${st.lastPackedFiles || 0} files → ${st.lastArchivesCreated || 0} archive(s) (${gb} GB) in ${(st.lastElapsedSec || 0).toFixed(1)}s`
            ));
          } else if (st && st.lastError) {
            showToast(L(`Ошибка Turbo Pack: ${st.lastError}`, `Turbo Pack failed: ${st.lastError}`));
          }
          await loadLayers(true);
        } else if (state.activeProfileId === pid) {
          await loadEngineDoctor();
        }
      } catch (_) {
        clearInterval(turboPollTimer);
        turboPollTimer = null;
      }
    }, 800);
  }

  // ---- PROFILE DISK STORAGE & DOWNLOADS CLEANER BAR ----
  async function loadProfileStorage() {
    const bar = document.getElementById('playerStorageBar');
    if (!bar || !state.activeProfileId) return;
    const curProf = (state.allProfiles || state.profiles || []).find(p => p.id === state.activeProfileId);
    const isCustom = Boolean(curProf && curProf.id && curProf.id.startsWith('custom-') && !curProf.isBuiltIn);
    if (!isCustom) {
      bar.classList.add('hidden');
      return;
    }
    bar.classList.remove('hidden');
    const ttl = document.getElementById('playerStorageTitle');
    const sub = document.getElementById('playerStorageSub');
    const cleanBtn = document.getElementById('playerCleanDlBtn');
    const cloneBtn = document.getElementById('playerCloneBtn');
    const openBtn  = document.getElementById('playerOpenProfDirBtn');
    const delBtn   = document.getElementById('playerDeleteProfBtn');

    if (cloneBtn) cloneBtn.onclick = () => cloneProfileZeroCopy(curProf);
    if (openBtn)  openBtn.onclick  = () => api('/api/system/open-folder', { method: 'POST', body: JSON.stringify({ target: 'profile', profileId: curProf.id }) }).catch(() => {});
    if (delBtn)   delBtn.onclick   = () => openDeleteProfileModal(curProf, 'full');

    const reqPid = curProf.id;
    try {
      const info = await api(`/api/profiles/storage?profileId=${encodeURIComponent(reqPid)}`);
      if (state.activeProfileId !== reqPid || !info || !info.ok) return;
      state.activeStorage = info;
      if (ttl) ttl.textContent = t('storage.onDisk', { size: formatBytes(info.totalBytes || 0) });
      if (sub) {
        sub.textContent = t('storage.detail', {
          mods: formatBytes(info.modsBytes || 0),
          dl: formatBytes(info.downloadsBytes || 0),
          dlFiles: info.downloadsFiles || 0,
          saves: formatBytes((info.overwriteBytes || 0) + (info.userForkBytes || 0))
        });
      }
      if (cleanBtn) {
        const hasDl = (info.downloadsBytes || 0) > 0;
        cleanBtn.classList.toggle('hidden', !hasDl);
        if (hasDl) {
          cleanBtn.textContent = t('storage.cleanBtnSize', { size: formatBytes(info.downloadsBytes) });
          cleanBtn.onclick = () => cleanProfileDownloads(curProf);
        }
      }
    } catch (_) {
      bar.classList.add('hidden');
    }
  }

  // ---- EXTERNAL NON-NEXUS MODS (BUNDLED / DIRECT / BROWSE: LOVERSLAB, DISCORD, ETC.) ----
  let extListExpanded = false;
  let extBatchRunning = false;
  let extBatchCancel  = false;
  async function loadProfileExternalMods() {
    const box  = document.getElementById('playerExternalModsBox');
    const ttl  = document.getElementById('playerExtTitle');
    const sub  = document.getElementById('playerExtSub');
    const list = document.getElementById('playerExtList');
    const prog = document.getElementById('extDirectProg');
    if (!box || !state.activeProfileId) return;
    const reqPid = state.activeProfileId;
    try {
      const r = await api(`/api/profile/external-mods?profileId=${encodeURIComponent(reqPid)}`);
      if (state.activeProfileId !== reqPid) return;
      const directs = (r && r.directItems) || [];
      const browses = (r && r.browseItems) || [];
      const bCnt    = (r && r.bundleCount) || 0;
      if (!r || !r.ok || (!directs.length && !browses.length && !bCnt)) {
        box.classList.add('hidden');
        return;
      }
      box.classList.remove('hidden');
      const allExt = [...directs, ...browses];
      const foundCnt = allExt.filter(x => x.installed).length;
      const missingDirects = directs.filter(x => !x.installed && x.resourceUrl && /^https?:\/\//i.test(x.resourceUrl));
      if (ttl) {
        ttl.textContent = allExt.length
          ? L(`Внешние моды коллекции (не с Nexus): найдено ${foundCnt} / ${allExt.length}`, `External Non-Nexus Mods: ${foundCnt} / ${allExt.length} found`)
          : L(`Встроенные моды коллекции (bundled): ${bCnt}`, `Bundled Collection Mods: ${bCnt}`);
      }
      if (sub) {
        const parts = [];
        if (bCnt > 0) parts.push(L(`📦 Встроено в collection.7z: ${bCnt} (монтируются автопилотом)`, `📦 Bundled in collection.7z: ${bCnt} (auto-mounted)`));
        if (directs.length) parts.push(L(`⬇ Прямых ссылок: ${directs.length}`, `⬇ Direct URLs: ${directs.length}`));
        if (browses.length) parts.push(L(`🔗 Ручных (LoversLab/Discord/др.): ${browses.length} — положите архивы в manual_mods\\`, `🔗 Manual links: ${browses.length} — drop archives into manual_mods\\`));
        sub.textContent = parts.join(' • ');
      }

      // 1-Click Sequential Batch Downloader for ALL missing Direct External URLs + Auto-Apply!
      const btnDlAll  = document.getElementById('btnExtDownloadAllDirect');
      const btnStopDl = document.getElementById('btnExtStopDirect');
      if (btnStopDl) {
        btnStopDl.classList.toggle('hidden', !extBatchRunning);
        btnStopDl.textContent = L('✕ Стоп', '✕ Stop');
        btnStopDl.onclick = () => {
          extBatchCancel = true;
          btnStopDl.disabled = true;
          showToast(L('Останавливаю очередь после текущего файла...', 'Stopping queue after current file...'));
        };
      }
      if (btnDlAll) {
        if (missingDirects.length > 0 && !extBatchRunning) {
          btnDlAll.classList.remove('hidden');
          btnDlAll.disabled = false;
          btnDlAll.textContent = L(`⬇ Скачать все прямые (${missingDirects.length})`, `⬇ Download All Direct (${missingDirects.length})`);
          btnDlAll.onclick = async () => {
            if (extBatchRunning) return;
            extBatchRunning = true;
            extBatchCancel  = false;
            btnDlAll.classList.add('hidden');
            if (btnStopDl) { btnStopDl.classList.remove('hidden'); btnStopDl.disabled = false; }
            if (prog) prog.classList.remove('hidden');
            let okCnt = 0, failCnt = 0;
            const total = missingDirects.length;
            try {
              for (let idx = 0; idx < total; idx++) {
                if (extBatchCancel) break;
                const item = missingDirects[idx];
                if (prog) prog.textContent = L(`[${idx + 1}/${total}] ⬇ Загрузка ${item.name}...`, `[${idx + 1}/${total}] ⬇ Downloading ${item.name}...`);
                let started = false;
                try {
                  const st = await api('/api/profile/download-direct', {
                    method: 'POST', body: JSON.stringify({ profileId: reqPid, url: item.resourceUrl, name: item.name })
                  });
                  started = Boolean(st && st.ok);
                } catch (_) { started = false; }
                if (!started) { failCnt++; continue; }
                while (true) {
                  await new Promise(res => setTimeout(res, 350));
                  const ps = await api('/api/profile/download-direct/status').catch(() => null);
                  if (!ps) continue;
                  if (ps.running) {
                    const pct = ps.totalBytes > 0 ? Math.round((ps.downloadedBytes / ps.totalBytes) * 100) : 0;
                    if (prog) prog.textContent = `[${idx + 1}/${total}] ⬇ ${ps.name}: ${formatBytes(ps.downloadedBytes)} / ${ps.totalBytes > 0 ? formatBytes(ps.totalBytes) : '?'} (${pct}%) • ${(Number(ps.speedMBs || 0) / 10).toFixed(1)} MB/s`;
                  } else {
                    if (ps.ok) okCnt++; else failCnt++;
                    break;
                  }
                }
              }
              if (okCnt > 0 && !extBatchCancel) {
                if (prog) prog.textContent = L(`⚙ Скачано ${okCnt}/${total} (ошибок: ${failCnt}) — автоматически распаковываю и подключаю в VFS...`, `⚙ Downloaded ${okCnt}/${total} (failed: ${failCnt}) — auto-extracting & mounting into VFS...`);
                try {
                  const ar = await api('/api/nexus/collection/apply-manifest', {
                    method: 'POST', body: JSON.stringify({ profileId: reqPid })
                  });
                  if (ar && ar.ok) {
                    showToast(L(
                      `✓ Готово! Скачано ${okCnt}/${total}, подключено плагинов: ${ar.pluginsEnabled || 0}!`,
                      `✓ Done! Downloaded ${okCnt}/${total}, mounted ${ar.pluginsEnabled || 0} plugins!`
                    ));
                    await loadLayers(true);
                  } else {
                    showToast(L(`Скачано ${okCnt}/${total} — нажми «⚙ Подхватить и настроить»`, `Downloaded ${okCnt}/${total} — click Apply & Auto-Configure`));
                  }
                } catch (_) {
                  showToast(L(`Скачано ${okCnt}/${total} — нажми «⚙ Подхватить и настроить»`, `Downloaded ${okCnt}/${total} — click Apply & Auto-Configure`));
                }
              } else {
                showToast(extBatchCancel
                  ? L(`Очередь остановлена: скачано ${okCnt}/${total}`, `Queue stopped: downloaded ${okCnt}/${total}`)
                  : L(`Загрузка завершена: скачано ${okCnt}/${total}, ошибок: ${failCnt}`, `Download finished: ${okCnt}/${total} ok, ${failCnt} failed`));
              }
            } finally {
              extBatchRunning = false;
              extBatchCancel  = false;
              if (prog) prog.classList.add('hidden');
              if (btnStopDl) btnStopDl.classList.add('hidden');
              loadProfileExternalMods();
            }
          };
        } else {
          btnDlAll.classList.add('hidden');
        }
      }

      const btnBrowser = document.getElementById('btnExtOpenBrowser');
      const openEmbeddedBrowser = async (itemsToOpen, startIdx = 0) => {
        if (!itemsToOpen || !itemsToOpen.length) return;
        try {
          const payload = {
            profileId: reqPid,
            language: i18n.currentCode || 'ru',
            startIndex: startIdx,
            items: itemsToOpen.map(x => ({
              name: x.name,
              expectedFilename: x.expectedFilename || x.name,
              url: x.resourceUrl,
              instructions: x.instructions || '',
              downloaded: !!x.installed
            }))
          };
          const br = await api('/api/browser/open', { method: 'POST', body: JSON.stringify(payload) });
          if (br && br.ok) {
            showToast(L('🌐 Открыт встроенный браузер STRATUM — файлы сохраняются прямо в manual_mods\\', '🌐 STRATUM Download Browser opened — files auto-save to manual_mods\\'));
            if (!window.__stratumBrowserPoll) {
              let lastDoneCnt = -1;
              window.__stratumBrowserPoll = setInterval(async () => {
                try {
                  const st = await api('/api/browser/status');
                  if (st && typeof st.downloadedCount === 'number' && st.downloadedCount !== lastDoneCnt) {
                    if (lastDoneCnt >= 0 && st.downloadedCount > lastDoneCnt) {
                      loadProfileExternalMods();
                    }
                    lastDoneCnt = st.downloadedCount;
                  }
                  if (!st || !st.open) {
                    clearInterval(window.__stratumBrowserPoll);
                    window.__stratumBrowserPoll = null;
                    loadProfileExternalMods();
                  }
                } catch (_) {}
              }, 1100);
            }
          }
        } catch (e) {
          showToast(L(`Ошибка запуска браузера: ${e.message}`, `Browser launch error: ${e.message}`));
        }
      };

      const browserEligible = browses.filter(x => x.resourceUrl && /^https?:\/\//i.test(x.resourceUrl));
      const missingBrowser  = browserEligible.filter(x => !x.installed);
      if (btnBrowser) {
        if (browserEligible.length > 0) {
          btnBrowser.classList.remove('hidden');
          btnBrowser.textContent = missingBrowser.length > 0
            ? L(`🌐 Установить доп. контент (${missingBrowser.length})`, `🌐 Download Extra Mods (${missingBrowser.length})`)
            : L(`🌐 Браузер STRATUM (${browserEligible.length})`, `🌐 STRATUM Browser (${browserEligible.length})`);
          btnBrowser.onclick = () => {
            const firstMiss = browserEligible.findIndex(x => !x.installed);
            openEmbeddedBrowser(browserEligible, firstMiss >= 0 ? firstMiss : 0);
          };
        } else {
          btnBrowser.classList.add('hidden');
        }
      }

      const btnOpen = document.getElementById('btnExtOpenManualDir');
      if (btnOpen) {
        btnOpen.textContent = L('📂 Папка manual_mods', '📂 manual_mods Folder');
        btnOpen.onclick = () => api('/api/system/open-folder', {
          method: 'POST', body: JSON.stringify({ target: 'manual_mods', profileId: reqPid })
        }).catch(() => {});
      }

      const btnApply = document.getElementById('btnExtApplyManual');
      if (btnApply) {
        const idleText = L('⚙ Подхватить и настроить', '⚙ Apply & Auto-Configure');
        btnApply.textContent = idleText;
        btnApply.onclick = async () => {
          btnApply.disabled = true;
          btnApply.textContent = L('⏳ Настройка...', '⏳ Configuring...');
          showToast(L('⚙ Распаковка ручных архивов, монтирование bundled\\ и автонастройка...', '⚙ Extracting manual mods, mounting bundled\\ & running autopilot...'));
          try {
            const ar = await api('/api/nexus/collection/apply-manifest', {
              method: 'POST', body: JSON.stringify({ profileId: reqPid })
            });
            if (ar && ar.ok) {
              showToast(L(
                `✓ Готово: плагинов=${ar.pluginsEnabled || 0} (полных=${ar.pluginsFullSlots || 0}, ESL=${ar.pluginsEslSlots || 0}), правил=${ar.modRulesResolved || 0}`,
                `✓ Done: plugins=${ar.pluginsEnabled || 0} (full=${ar.pluginsFullSlots || 0}, ESL=${ar.pluginsEslSlots || 0}), rules=${ar.modRulesResolved || 0}`
              ));
              await loadLayers(true);
            } else {
              showToast(L('Ошибка автонастройки сборки', 'Autopilot failed'));
            }
          } catch (_) {
            showToast(L('Ошибка автонастройки сборки', 'Autopilot failed'));
          } finally {
            btnApply.disabled = false;
            btnApply.textContent = idleText;
          }
        };
      }

      const btnTog = document.getElementById('btnExtToggleList');
      if (btnTog && list) {
        if (foundCnt < allExt.length && allExt.length > 0) extListExpanded = true;
        list.classList.toggle('hidden', !extListExpanded || !allExt.length);
        btnTog.classList.toggle('hidden', !allExt.length);
        btnTog.textContent = extListExpanded ? L('▴ Свернуть', '▴ Hide') : L(`▾ Список (${allExt.length})`, `▾ List (${allExt.length})`);
        btnTog.onclick = () => {
          extListExpanded = !extListExpanded;
          list.classList.toggle('hidden', !extListExpanded);
          btnTog.textContent = extListExpanded ? L('▴ Свернуть', '▴ Hide') : L(`▾ Список (${allExt.length})`, `▾ List (${allExt.length})`);
        };
      }

      if (list) {
        list.innerHTML = '';
        allExt.forEach(item => {
          const row = document.createElement('div');
          row.className = 'ext-row' + (item.installed ? ' ok' : '');
          const isDir = (item.resourceType === 'direct');
          const pillCls = item.installed ? 'done' : (isDir ? 'direct' : 'browse');
          const pillTxt = item.installed ? '✓ OK' : (isDir ? 'DIRECT' : 'MANUAL');
          row.innerHTML = `
            <div class="ext-row-left">
              <span class="ext-pill ${pillCls}">${pillTxt}</span>
              <span class="ext-row-name" title="${escHtml(item.name)}">${escHtml(item.name)}</span>
            </div>
            <div class="ext-head-actions">
              ${isDir && !item.installed && item.resourceUrl ? `<button class="action-btn cyan small btn-ext-dl">${L('⬇ Скачать', '⬇ Download')}</button>` : ''}
              ${!isDir && item.resourceUrl ? `<button class="action-btn amber small btn-ext-web">${L('🌐 В браузере', '🌐 In Browser')}</button>` : ''}
              ${item.resourceUrl ? `<button class="action-btn ghost small btn-ext-open" title="${L('Открыть во внешнем браузере', 'Open in external browser')}">↗</button>` : ''}
            </div>
          `;
          const wBtn = row.querySelector('.btn-ext-web');
          if (wBtn) wBtn.onclick = () => {
            const idxInQueue = browserEligible.findIndex(x => x.name === item.name && x.resourceUrl === item.resourceUrl);
            openEmbeddedBrowser(browserEligible, idxInQueue >= 0 ? idxInQueue : 0);
          };
          const oBtn = row.querySelector('.btn-ext-open');
          if (oBtn) oBtn.onclick = () => api('/api/system/open-folder', {
            method: 'POST', body: JSON.stringify({ target: 'external_url', url: item.resourceUrl })
          }).catch(() => {});

          const dBtn = row.querySelector('.btn-ext-dl');
          if (dBtn) dBtn.onclick = async () => {
            dBtn.disabled = true;
            try {
              const st = await api('/api/profile/download-direct', {
                method: 'POST', body: JSON.stringify({ profileId: reqPid, url: item.resourceUrl, name: item.name })
              });
              if (st && st.ok && prog) {
                prog.classList.remove('hidden');
                prog.textContent = L(`⬇ Загрузка ${item.name}...`, `⬇ Downloading ${item.name}...`);
                const pollDirect = async () => {
                  while (true) {
                    await new Promise(res => setTimeout(res, 400));
                    const ps = await api('/api/profile/download-direct/status');
                    if (ps.running) {
                      const pct = ps.totalBytes > 0 ? Math.round((ps.downloadedBytes / ps.totalBytes) * 100) : 0;
                      prog.textContent = `⬇ ${ps.name}: ${formatBytes(ps.downloadedBytes)} / ${ps.totalBytes > 0 ? formatBytes(ps.totalBytes) : '?'} (${pct}%) • ${(Number(ps.speedMBs || 0) / 10).toFixed(1)} MB/s`;
                    } else {
                      prog.classList.add('hidden');
                      showToast(ps.ok
                        ? L(`✓ Скачан ${ps.name} — нажмите «Подхватить и настроить»!`, `✓ Downloaded ${ps.name} — click Apply!`)
                        : L(`Ошибка загрузки ${ps.name}: ${ps.error}`, `Download failed: ${ps.error}`));
                      loadProfileExternalMods();
                      break;
                    }
                  }
                };
                pollDirect();
              }
            } catch (_) {
              dBtn.disabled = false;
              showToast(L('Не удалось начать загрузку', 'Failed to start download'));
            }
          };
          list.appendChild(row);
        });
      }
    } catch (_) {
      box.classList.add('hidden');
    }
  }

  // ---- LAYERS & REAL CONFLICT MATRIX ----
  async function loadLayers(forceRefresh = false, opts = {}) {
    const listEl = document.getElementById('modList');
    if (forceRefresh || !state.layerData) {
      listEl.innerHTML = `<div class="loading-state">${t('arch.scanning')}</div>`;
      modVScroll.mounted = false;
    }
    const url = `/api/layers?profileId=${encodeURIComponent(state.activeProfileId)}${forceRefresh ? '&refresh=1' : ''}`;
    const d = await api(url);
    state.layerData = d;
    updateDynamicSummaryLabels();
    renderModTable();
    loadPluginOrder(forceRefresh);
    if (!opts.skipSidePanels) {
      loadPreflight();
      loadEngineDoctor();
      loadProfileStorage();
      loadProfileExternalMods();
    }
  }

  function dotClassForMod(m) {
    if (m.isFork) return 'dot-fork';
    const s = m.strata || [];
    if (s.includes('f4se')) return 'dot-f4se';
    if (s.includes('scripts')) return 'dot-scripts';
    if (s.includes('plugins')) return 'dot-plugins';
    if (s.includes('textures') || s.includes('meshes')) return 'dot-textures';
    return 'dot-base';
  }

  // High-FPS Virtual Scroller + Single Event Delegation for 4,000+ Mod Lists
  const modVScroll = {
    items: [],
    offsets: [],
    totalH: 0,
    byIndex: new Map(),
    mounted: false,
    rafId: 0,
    lastStart: -1,
    lastEnd: -1,
    delegatedBound: false
  };

  function getModRowMetrics() {
    const compact = document.body.classList.contains('density-compact');
    return { rowH: compact ? 30 : 39, divH: 30 };
  }

  function bindModListDelegation() {
    if (modVScroll.delegatedBound) return;
    const listEl = document.getElementById('modList');
    if (!listEl) return;
    modVScroll.delegatedBound = true;

    listEl.addEventListener('scroll', () => {
      if (!modVScroll.mounted || modVScroll.rafId) return;
      modVScroll.rafId = requestAnimationFrame(() => {
        modVScroll.rafId = 0;
        paintModVirtualWindow(false);
      });
    }, { passive: true });

    window.addEventListener('resize', () => {
      if (modVScroll.mounted) paintModVirtualWindow(true);
    }, { passive: true });

    listEl.addEventListener('click', async (e) => {
      const row = e.target.closest('.mod-row');
      if (!row) return;
      const modIdx = Number(row.dataset.modIndex);
      const m = modVScroll.byIndex.get(modIdx);
      if (!m) return;

      const idChip = e.target.closest('.mod-id-chip');
      if (idChip) {
        e.stopPropagation();
        if (e.shiftKey) {
          state.pluginFilter = 'all';
          document.querySelectorAll('.pl-filter-pill').forEach(b => b.classList.toggle('active', b.dataset.plFilter === 'all'));
          switchArchSubTab('plugins');
          const sEl = document.getElementById('modSearch');
          if (sEl) { sEl.value = m.name; state.search = m.name; }
          renderPluginTable();
          return;
        }
        copyLoadIndexPrefix(idChip, idChip.dataset.copyPrefix || '', idChip.dataset.pluginName || m.name, idChip.dataset.slotKind || 'esp');
        return;
      }

      if (e.target.closest('.chk-box')) {
        e.stopPropagation();
        await api('/api/mod/toggle', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, index: m.index })
        });
        showToast(t(m.enabled ? 'toast.disabled' : 'toast.enabled', { name: m.name }));
        await loadLayers(false, { skipSidePanels: true });
        return;
      }

      if (e.target.closest('.row-act-btn.pin')) {
        e.stopPropagation();
        const r = await api('/api/fork/toggle-zone', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, index: m.index })
        });
        if (r.ok) {
          showToast(t(r.isFork ? 'fork.toast.pinned' : 'fork.toast.unpinned', { name: r.name }));
          await loadLayers(false, { skipSidePanels: true });
        }
        return;
      }

      if (e.target.closest('.row-act-btn.unlink')) {
        e.stopPropagation();
        const r = await api('/api/fork/remove', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, index: m.index })
        });
        if (r.ok) {
          showToast(t('fork.toast.removed', { name: r.removedName }));
          await loadLayers(false, { skipSidePanels: true });
        }
        return;
      }

      const mb = e.target.closest('.move-btn');
      if (mb) {
        e.stopPropagation();
        const dir = Number(mb.dataset.dir);
        const toIdx = m.index + dir;
        if (!state.layerData || toIdx < 0 || toIdx >= state.layerData.mods.length) return;
        await api('/api/mod/move', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, from: m.index, to: toIdx })
        });
        await loadLayers(false, { skipSidePanels: true });
        return;
      }

      openConflictDrawer(m.index);
    });

    // Double-click priority number to jump directly to priority #N
    listEl.addEventListener('dblclick', async (e) => {
      const pEl = e.target.closest('.prio-num');
      if (!pEl || !state.layerData) return;
      e.stopPropagation();
      const row = pEl.closest('.mod-row');
      if (!row) return;
      const fromIdx = Number(row.dataset.modIndex);
      const m = modVScroll.byIndex.get(fromIdx);
      if (!m) return;
      const total = state.layerData.mods.length;
      const raw = window.prompt(t('arch.dnd.jumpPrompt', { name: m.name, max: total }), String(m.priority));
      if (raw === null) return;
      const targetPrio = Math.max(1, Math.min(total, parseInt(raw, 10) || m.priority));
      const toIdx = targetPrio - 1;
      if (toIdx === fromIdx) return;
      const r = await api('/api/mod/move', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, from: fromIdx, to: toIdx })
      });
      if (r && r.reason === 'zone_boundary') {
        showToast(t('arch.dnd.zoneBoundary'));
      } else if (r && r.ok) {
        showToast(t('arch.dnd.moved', { name: m.name, prio: targetPrio }));
        await loadLayers(false, { skipSidePanels: true });
      }
    });

    // HTML5 Drag-and-Drop mod priority reordering (virtual-scroll safe)
    let dragFromIdx = -1;
    let dragFromFork = false;
    let dragOverRow = null;
    let dragDropAfter = false;

    const clearDragVisuals = () => {
      if (dragOverRow) {
        dragOverRow.classList.remove('drag-over-top', 'drag-over-bottom');
        dragOverRow = null;
      }
      listEl.querySelectorAll('.mod-row.dragging').forEach(el => el.classList.remove('dragging'));
    };

    listEl.addEventListener('dragstart', (e) => {
      const row = e.target.closest('.mod-row');
      if (!row) return;
      const idx = Number(row.dataset.modIndex);
      const m = modVScroll.byIndex.get(idx);
      if (!m) return;
      dragFromIdx = idx;
      dragFromFork = !!m.isFork;
      row.classList.add('dragging');
      if (e.dataTransfer) {
        e.dataTransfer.effectAllowed = 'move';
        e.dataTransfer.setData('text/plain', String(idx));
      }
    });

    listEl.addEventListener('dragover', (e) => {
      if (dragFromIdx < 0) return;
      const row = e.target.closest('.mod-row');
      if (!row) return;
      const targetIdx = Number(row.dataset.modIndex);
      const targetMod = modVScroll.byIndex.get(targetIdx);
      if (!targetMod || targetIdx === dragFromIdx || !!targetMod.isFork !== dragFromFork) {
        if (dragOverRow) {
          dragOverRow.classList.remove('drag-over-top', 'drag-over-bottom');
          dragOverRow = null;
        }
        return;
      }
      e.preventDefault();
      if (e.dataTransfer) e.dataTransfer.dropEffect = 'move';
      const rect = row.getBoundingClientRect();
      const after = (e.clientY - rect.top) > (rect.height * 0.5);
      if (dragOverRow && dragOverRow !== row) {
        dragOverRow.classList.remove('drag-over-top', 'drag-over-bottom');
      }
      dragOverRow = row;
      dragDropAfter = after;
      row.classList.toggle('drag-over-top', !after);
      row.classList.toggle('drag-over-bottom', after);
    });

    listEl.addEventListener('drop', async (e) => {
      if (dragFromIdx < 0) return;
      const row = e.target.closest('.mod-row');
      const fromIdx = dragFromIdx;
      const after = dragDropAfter;
      dragFromIdx = -1;
      clearDragVisuals();
      if (!row || !state.layerData) return;
      e.preventDefault();
      const targetIdx = Number(row.dataset.modIndex);
      const fromMod = modVScroll.byIndex.get(fromIdx);
      const targetMod = modVScroll.byIndex.get(targetIdx);
      if (!fromMod || !targetMod || targetIdx === fromIdx) return;
      if (!!fromMod.isFork !== !!targetMod.isFork) {
        showToast(t('arch.dnd.zoneBoundary'));
        return;
      }
      let toIdx = after
        ? (fromIdx < targetIdx ? targetIdx : targetIdx + 1)
        : (fromIdx < targetIdx ? targetIdx - 1 : targetIdx);
      toIdx = Math.max(0, Math.min(state.layerData.mods.length - 1, toIdx));
      if (toIdx === fromIdx) return;
      const r = await api('/api/mod/move', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, from: fromIdx, to: toIdx })
      });
      if (r && r.reason === 'zone_boundary') {
        showToast(t('arch.dnd.zoneBoundary'));
      } else if (r && r.ok) {
        showToast(t('arch.dnd.moved', { name: fromMod.name, prio: toIdx + 1 }));
        await loadLayers(false, { skipSidePanels: true });
      }
    });

    listEl.addEventListener('dragend', () => {
      dragFromIdx = -1;
      clearDragVisuals();
    });
  }

  function findFirstIndexAtY(offsets, y) {
    if (!offsets || offsets.length <= 1) return 0;
    let lo = 0, hi = offsets.length - 2;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (offsets[mid + 1] <= y) lo = mid + 1;
      else hi = mid;
    }
    return lo;
  }

  function paintModVirtualWindow(forceRepaint) {
    const listEl = document.getElementById('modList');
    if (!listEl || !modVScroll.mounted || !modVScroll.items.length) return;

    const stageEl = listEl.querySelector('.mod-vscroll-stage');
    const bodyEl  = listEl.querySelector('.mod-vscroll-rows');
    if (!stageEl || !bodyEl) return;

    const viewH = listEl.clientHeight || 640;
    const scrollY = Math.max(0, Math.min(listEl.scrollTop, Math.max(0, modVScroll.totalH - viewH)));
    const overscan = 16;
    const total = modVScroll.items.length;

    let start = Math.max(0, findFirstIndexAtY(modVScroll.offsets, scrollY) - overscan);
    let end = findFirstIndexAtY(modVScroll.offsets, scrollY + viewH) + overscan + 1;
    if (end > total) end = total;

    if (!forceRepaint && start === modVScroll.lastStart && end === modVScroll.lastEnd) return;
    modVScroll.lastStart = start;
    modVScroll.lastEnd = end;

    const topH = modVScroll.offsets[start] || 0;
    if (forceRepaint) {
      stageEl.style.height = modVScroll.totalH + 'px';
    }
    bodyEl.style.transform = `translate3d(0, ${topH}px, 0)`;

    const tipRaise     = t('arch.tip.raise');
    const tipLower     = t('arch.tip.lower');
    const tipToggle    = t('arch.tip.toggle');
    const tipPin       = t('fork.tip.pin');
    const tipUnpin     = t('fork.tip.unpin');
    const tipUnlink    = t('fork.tip.unlink');
    const forkBadgeTxt = t('fork.badge');
    const seLabel      = currentScriptExtenderLabel();

    const parts = [];
    for (let i = start; i < end; i++) {
      const it = modVScroll.items[i];
      if (it.type === 'divider') {
        parts.push(`<div class="${it.cls}">${escHtml(it.text)}</div>`);
        continue;
      }
      const m = it.m;
      const hasOrphan = Array.isArray(m.missingMasters) && m.missingMasters.length > 0;
      const cls = 'mod-row'
        + (m.isFork ? ' is-fork' : '')
        + (m.isFork && state.cleanTestMode ? ' fork-muted' : '')
        + (hasOrphan ? ' has-orphan' : '')
        + (m.enabled ? '' : ' disabled')
        + (state.selectedModIdx === m.index ? ' selected' : '');

      let confHtml = '<span class="badge-clean">—</span>';
      if (m.winCount > 0 || m.loseCount > 0) {
        confHtml = '';
        if (m.winCount > 0)  confHtml += `<span class="badge-win" title="${escHtml(t('arch.tip.wins', { count: m.winCount }))}">▲${m.winCount}</span>`;
        if (m.loseCount > 0) confHtml += `<span class="badge-lose" title="${escHtml(t('arch.tip.loses', { count: m.loseCount }))}">▼${m.loseCount}</span>`;
      }
      const forkBadge   = m.isFork ? `<span class="fork-tag">${escHtml(forkBadgeTxt)}</span>` : '';
      const orphanBadge = hasOrphan ? `<span class="orphan-tag" title="${escHtml(m.missingMasters.join(' | '))}">${escHtml(t('fork.orphan.badge'))} (${m.missingMasters.length})</span>` : '';
      const f4seBadge   = (m.strata || []).includes('f4se') ? `<span class="mod-tag">${escHtml(seLabel)}</span>` : '';
      let idBadgeHtml   = '';
      const badges = m.enabled ? (state.modPluginBadges && state.modPluginBadges[m.name]) : null;
      if (Array.isArray(badges) && badges.length > 0) {
        const first = badges[0];
        const isEsl = first.slotKind === 'esl' || first.slotKind === 'esp_fe' || first.slotKind === 'esm_fe';
        const isMed = first.slotKind === 'medium';
        const chipCls = 'mod-id-chip' + (first.overflow ? ' ovf' : isEsl ? ' esl' : isMed ? ' med' : '');
        const lbl = badges.length > 1 ? `${first.loadIndex} +${badges.length - 1}` : first.loadIndex;
        const summaryList = badges.map(b => `${b.name} → ${b.loadIndex} (${b.consolePrefix})`).join(' | ');
        const tip = t('plugins.tip.copyModChip', { prefix: first.consolePrefix, list: summaryList });
        idBadgeHtml = `<button type="button" class="${chipCls}" data-copy-prefix="${escHtml(first.consolePrefix)}" data-plugin-name="${escHtml(first.name)}" data-slot-kind="${escHtml(first.slotKind)}" title="${escHtml(tip)}">${escHtml(lbl)}</button>`;
      }
      const unlinkHtml  = m.isFork ? `<button class="row-act-btn unlink" title="${escHtml(tipUnlink)}">✕</button>` : '';
      const safeName    = escHtml(m.name);

      parts.push(`
        <div class="${cls}" data-mod-index="${m.index}" draggable="true">
          <div class="mod-name-cell">
            <span class="stratum-dot ${dotClassForMod(m)}"></span>
            <span class="mod-title" title="${safeName}">${safeName}</span>
            ${idBadgeHtml}${forkBadge}${orphanBadge}${f4seBadge}
          </div>
          <div class="prio-cell">
            <button class="move-btn" data-dir="-1" title="${escHtml(tipRaise)}">▲</button>
            <span class="prio-num" title="${escHtml(t('arch.dnd.jumpTip'))}">${m.priority}</span>
            <button class="move-btn" data-dir="1" title="${escHtml(tipLower)}">▼</button>
          </div>
          <div class="conf-cell">${confHtml}</div>
          <div class="size-cell">${formatBytes(m.totalBytes)}</div>
          <div class="act-cell">
            <button class="row-act-btn pin" title="${escHtml(m.isFork ? tipUnpin : tipPin)}">⎇</button>
            ${unlinkHtml}
            <div class="chk-box ${m.enabled ? 'on' : ''}" title="${escHtml(tipToggle)}">${m.enabled ? '✓' : ''}</div>
          </div>
        </div>
      `);
    }
    bodyEl.innerHTML = parts.join('');
  }

  function renderModTable() {
    bindModListDelegation();
    const listEl = document.getElementById('modList');
    if (!state.layerData) return;
    const q = state.search.trim().toLowerCase();

    const filtered = state.layerData.mods.filter(m => {
      if (q && !m.name.toLowerCase().includes(q)) return false;
      if (state.filterMode === 'fork' && !m.isFork) return false;
      if (state.filterMode === 'conflicts' && m.winCount === 0 && m.loseCount === 0) return false;
      if (state.filterMode === 'f4se' && !(m.strata || []).includes('f4se')) return false;
      if (state.activeSlice) {
        const s = m.strata || [];
        if (state.activeSlice === 'fork') {
          if (!m.isFork) return false;
        } else if (state.activeSlice === 'textures') {
          if (!s.includes('textures') && !s.includes('meshes')) return false;
        } else if (state.activeSlice === 'plugins') {
          if (!s.includes('plugins') && !s.includes('base')) return false;
        } else if (!s.includes(state.activeSlice)) {
          return false;
        }
      }
      return true;
    });

    if (!filtered.length) {
      modVScroll.items = [];
      modVScroll.offsets = [];
      modVScroll.totalH = 0;
      modVScroll.mounted = false;
      const isTrulyEmptyPack = (state.layerData.mods.length === 0 && !q && state.filterMode === 'all' && !state.activeSlice);
      if (isTrulyEmptyPack) {
        const curProf = (state.allProfiles || state.profiles || []).find(p => p.id === state.activeProfileId);
        const packNm = (curProf && profLabel(curProf)) || state.layerData.profileName || 'STRATUM';
        listEl.innerHTML = `
          <div class="empty-pack-guide">
            <div class="epg-head">
              <div class="epg-eyebrow">${escHtml(t('emptyPack.eyebrow'))}</div>
              <div class="epg-title">${escHtml(t('emptyPack.title', { name: packNm }))}</div>
              <div class="epg-sub">${escHtml(t('emptyPack.sub'))}</div>
            </div>
            <div class="epg-steps">
              <div class="epg-card sheen-surface">
                <div class="epg-step-badge">1 • ${escHtml(t('emptyPack.s1Tag'))}</div>
                <div class="epg-card-title">${escHtml(t('emptyPack.s1Title'))}</div>
                <div class="epg-card-desc">${escHtml(t('emptyPack.s1Desc'))}</div>
                <div class="epg-card-actions">
                  <button class="ribbon-btn ribbon-violet" id="epgBtnTools">${escHtml(t('emptyPack.s1Btn'))}</button>
                </div>
              </div>
              <div class="epg-card sheen-surface">
                <div class="epg-step-badge">2 • ${escHtml(t('emptyPack.s2Tag'))}</div>
                <div class="epg-card-title">${escHtml(t('emptyPack.s2Title'))}</div>
                <div class="epg-card-desc">${escHtml(t('emptyPack.s2Desc'))}</div>
                <div class="epg-card-actions">
                  <button class="ribbon-btn ribbon-emerald" id="epgBtnFork">${escHtml(t('emptyPack.s2BtnFork'))}</button>
                  <button class="ribbon-btn ribbon-cyan" id="epgBtnNexus">${escHtml(t('emptyPack.s2BtnNexus'))}</button>
                </div>
              </div>
              <div class="epg-card sheen-surface">
                <div class="epg-step-badge">3 • ${escHtml(t('emptyPack.s3Tag'))}</div>
                <div class="epg-card-title">${escHtml(t('emptyPack.s3Title'))}</div>
                <div class="epg-card-desc">${escHtml(t('emptyPack.s3Desc'))}</div>
                <div class="epg-card-actions">
                  <button class="ribbon-btn ribbon-cyan" id="epgBtnTweaks">${escHtml(t('emptyPack.s3BtnTweaks'))}</button>
                  <button class="ribbon-btn" id="epgBtnSort">${escHtml(t('emptyPack.s3BtnSort'))}</button>
                </div>
              </div>
            </div>
          </div>
        `;
        const bTools = document.getElementById('epgBtnTools');
        const bFork  = document.getElementById('epgBtnFork');
        const bNexus = document.getElementById('epgBtnNexus');
        const bTweak = document.getElementById('epgBtnTweaks');
        const bSort  = document.getElementById('epgBtnSort');
        if (bTools) bTools.onclick = () => openToolsModal();
        if (bFork)  bFork.onclick  = () => openForkModal();
        if (bNexus) bNexus.onclick = () => switchView('nexus');
        if (bTweak) bTweak.onclick = () => openTweakModal();
        if (bSort)  bSort.onclick  = () => openSmartSortModal();
      } else {
        listEl.innerHTML = `<div class="loading-state">${t('arch.emptyFilter')}</div>`;
      }
      return;
    }

    const { rowH, divH } = getModRowMetrics();
    const hasAnyFork = filtered.some(m => m.isFork);
    const hasAnyBase = filtered.some(m => !m.isFork);
    let emittedForkBanner = false;
    let emittedBaseBanner = false;

    const items = [];
    const offsets = [];
    const byIndex = new Map();
    let y = 0;

    for (let i = 0; i < filtered.length; i++) {
      const m = filtered[i];
      if (hasAnyFork && m.isFork && !emittedForkBanner) {
        items.push({
          type: 'divider',
          cls: 'zone-divider ' + (state.cleanTestMode ? 'zone-muted' : 'zone-fork'),
          text: t(state.cleanTestMode ? 'fork.zone.muted' : 'fork.zone.user')
        });
        offsets.push(y);
        y += divH;
        emittedForkBanner = true;
      }
      if (hasAnyFork && hasAnyBase && !m.isFork && !emittedBaseBanner) {
        items.push({
          type: 'divider',
          cls: 'zone-divider zone-base',
          text: t('fork.zone.base')
        });
        offsets.push(y);
        y += divH;
        emittedBaseBanner = true;
      }
      items.push({ type: 'mod', m });
      offsets.push(y);
      y += rowH;
      byIndex.set(m.index, m);
    }
    offsets.push(y);

    modVScroll.items = items;
    modVScroll.offsets = offsets;
    modVScroll.totalH = y;
    modVScroll.byIndex = byIndex;

    if (!modVScroll.mounted || !listEl.querySelector('.mod-vscroll-stage')) {
      listEl.innerHTML = '<div class="mod-vscroll-stage"><div class="mod-vscroll-rows"></div></div>';
      modVScroll.mounted = true;
    }
    modVScroll.lastStart = -1;
    modVScroll.lastEnd = -1;
    paintModVirtualWindow(true);
  }

  async function openConflictDrawer(modIdx) {
    state.selectedModIdx = modIdx;
    renderModTable();
    const d = await api(`/api/mod-conflicts?profileId=${encodeURIComponent(state.activeProfileId)}&index=${modIdx}`);
    document.getElementById('drawerModName').textContent = d.modName || 'Mod';
    document.getElementById('drawerCounts').textContent = t('drawer.counts', { wins: d.winCount || 0, loses: d.loseCount || 0 });
    const body = document.getElementById('drawerBody');
    let orphanHtml = '';
    if (d.missingMasters && d.missingMasters.length) {
      orphanHtml = `<div class="orphan-drawer-box"><strong>${t('fork.orphan.drawerTitle')}</strong>${d.missingMasters.map(x => `<div>• ${x}</div>`).join('')}</div>`;
    }
    if (!d.conflicts || !d.conflicts.length) {
      body.innerHTML = orphanHtml + `<div style="color:#64748b;padding:12px 0">${t('drawer.clean')}</div>`;
    } else {
      const lblWin  = t('drawer.wins');
      const lblLose = t('drawer.loses');
      const pfxOver = t('drawer.over');
      const pfxBy   = t('drawer.by');
      const forkTag = t('fork.drawer.tag');
      body.innerHTML = orphanHtml + d.conflicts.map(c => {
        const isForkVsBase = (d.isFork && c.thisWins && !c.otherIsFork) || (!d.isFork && !c.thisWins && c.otherIsFork);
        const fPill = isForkVsBase ? `<span class="fork-drawer-pill">${forkTag}</span>` : '';
        return `
          <div class="conf-line">
            <span class="${c.thisWins ? 'conf-dir-win' : 'conf-dir-lose'}">${c.thisWins ? lblWin : lblLose}</span>
            ${fPill}
            <span class="conf-path" title="${c.path}">${c.path}</span>
            <span class="conf-other" title="${c.otherMod}">${c.thisWins ? pfxOver : pfxBy}${c.otherMod}</span>
          </div>
        `;
      }).join('');
    }
    document.getElementById('conflictDrawer').classList.remove('hidden');
  }
  document.getElementById('closeDrawerBtn').onclick = () => {
    state.selectedModIdx = null;
    document.getElementById('conflictDrawer').classList.add('hidden');
    renderModTable();
  };

  // Filters & 3D VFS Stack Slice Selection (debounced search for 4,000+ mod lists)
  let modSearchTimer = 0;
  document.getElementById('modSearch').addEventListener('input', (e) => {
    state.search = e.target.value;
    clearTimeout(modSearchTimer);
    modSearchTimer = setTimeout(() => {
      if (state.archSubTab === 'plugins') {
        const plEl = document.getElementById('pluginList');
        if (plEl) plEl.scrollTop = 0;
        renderPluginTable();
      } else {
        const listEl = document.getElementById('modList');
        if (listEl) listEl.scrollTop = 0;
        renderModTable();
      }
    }, 110);
  });

  // ---- V1.7.7: PLUGINS / LOAD ORDER SUB-TAB & MO2-STYLE HEX MOD INDEX ----
  function formatConsoleSample(prefix, slotKind) {
    if (!prefix) return '';
    if (slotKind === 'esl' || slotKind === 'esp_fe' || slotKind === 'esm_fe') return `${prefix}800`;
    if (slotKind === 'medium') return `${prefix}0800`;
    if (slotKind === 'module') return `#${prefix}`;
    return `${prefix}000800`;
  }

  async function copyLoadIndexPrefix(el, prefix, pluginName, slotKind) {
    if (!prefix) return;
    let copied = false;
    try {
      if (navigator.clipboard && navigator.clipboard.writeText) {
        await navigator.clipboard.writeText(prefix);
        copied = true;
      }
    } catch (_) {}
    if (!copied) {
      try {
        const ta = document.createElement('textarea');
        ta.value = prefix;
        ta.style.position = 'fixed';
        ta.style.opacity = '0';
        document.body.appendChild(ta);
        ta.select();
        document.execCommand('copy');
        document.body.removeChild(ta);
      } catch (_) {}
    }
    if (el) {
      el.classList.add('copied');
      setTimeout(() => el.classList.remove('copied'), 750);
    }
    const sample = formatConsoleSample(prefix, slotKind);
    showToast(t('plugins.toast.copied', { prefix, name: pluginName || '', sample }));
  }

  function updateArchSearchPlaceholder() {
    const searchEl = document.getElementById('modSearch');
    if (!searchEl) return;
    if (state.archSubTab === 'plugins') {
      const pCnt = (state.loadOrderData && Array.isArray(state.loadOrderData.entries)) ? state.loadOrderData.entries.length : 0;
      searchEl.setAttribute('placeholder', t('plugins.searchPlaceholder', { count: pCnt }));
    } else if (state.layerData) {
      searchEl.setAttribute('placeholder', t('arch.searchPlaceholder', { count: state.layerData.totalMods }));
    }
  }

  function switchArchSubTab(which) {
    const tab = (which === 'plugins') ? 'plugins' : 'mods';
    state.archSubTab = tab;
    document.querySelectorAll('#archSubtabs .arch-subtab').forEach(btn => {
      const active = btn.dataset.atab === tab;
      btn.classList.toggle('active', active);
      btn.setAttribute('aria-selected', active ? 'true' : 'false');
    });
    const isPlugins = (tab === 'plugins');
    const modsHead = document.getElementById('archModsTableHead');
    const modsList = document.getElementById('modList');
    const modsFlt  = document.getElementById('archModsFilterGroup');
    const plPane   = document.getElementById('archPluginsPane');
    const plFlt    = document.getElementById('archPluginsFilterGroup');
    if (modsHead) modsHead.classList.toggle('hidden', isPlugins);
    if (modsList) modsList.classList.toggle('hidden', isPlugins);
    if (modsFlt)  modsFlt.classList.toggle('hidden', isPlugins);
    if (plPane)   plPane.classList.toggle('hidden', !isPlugins);
    if (plFlt)    plFlt.classList.toggle('hidden', !isPlugins);
    updateArchSearchPlaceholder();
    if (isPlugins) {
      if (!state.loadOrderData || state.loadOrderData.profileId !== state.activeProfileId) {
        loadPluginOrder(false);
      } else {
        renderPluginTable();
      }
    } else {
      renderModTable();
    }
  }

  let plReqSeq = 0;
  async function loadPluginOrder(forceRefresh = false) {
    const pid = state.activeProfileId;
    if (!pid) return;
    const seq = ++plReqSeq;
    if (state.loadOrderData && state.loadOrderData.profileId !== pid) {
      state.loadOrderData = null;
      state.modPluginBadges = {};
      const cntEl0 = document.getElementById('archPluginsTabCnt');
      if (cntEl0) cntEl0.textContent = '0';
      if (state.archSubTab === 'plugins') renderPluginTable();
    }
    try {
      const url = `/api/load-order?profileId=${encodeURIComponent(pid)}&includeImplicit=1${forceRefresh ? '&refresh=1' : ''}`;
      const r = await api(url);
      if (seq !== plReqSeq || pid !== state.activeProfileId) return;
      if (!r || !r.ok) return;
      state.loadOrderData = r;
      state.modPluginBadges = r.modPluginBadges || {};
      const cntEl = document.getElementById('archPluginsTabCnt');
      if (cntEl) cntEl.textContent = String(r.activeCount || 0);
      const isCreationEsl = (r.indexScheme === 'creation_hex_esl' || r.indexScheme === 'creation_hex_starfield');
      document.querySelectorAll('#archPluginsFilterGroup .pl-creation-only').forEach(btn => {
        btn.classList.toggle('hidden', !isCreationEsl);
      });
      if (!isCreationEsl && (state.pluginFilter === 'full' || state.pluginFilter === 'esl')) {
        state.pluginFilter = 'all';
        document.querySelectorAll('.pl-filter-pill').forEach(b => b.classList.toggle('active', b.dataset.plFilter === 'all'));
      }
      if (state.archSubTab === 'plugins') {
        updateArchSearchPlaceholder();
        renderPluginTable();
      } else if (state.layerData && modVScroll.mounted) {
        paintModVirtualWindow(true);
      }
    } catch (_) {}
  }

  async function savePluginOrderFromEntries(entries) {
    const toSave = entries
      .filter(e => !e.isImplicit && (!e.unlisted || e.enabled))
      .map(e => ({ name: e.name, enabled: !!e.enabled }));
    const r = await api('/api/load-order', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId, entries: toSave })
    });
    if (r && r.ok) {
      await loadPluginOrder(false);
      const act = (state.loadOrderData && state.loadOrderData.activeCount) || 0;
      showToast(t('plugins.toast.saved', { count: act }));
      loadEngineDoctor();
    }
  }

  const plVScroll = {
    items: [],
    canReorder: false,
    rowH: 37,
    totalH: 0,
    mounted: false,
    rafId: 0,
    lastStart: -1,
    lastEnd: -1
  };
  let plDelegatedBound = false;
  let plDragName = '';
  function bindPluginListDelegation() {
    if (plDelegatedBound) return;
    const listEl = document.getElementById('pluginList');
    if (!listEl) return;
    plDelegatedBound = true;

    listEl.addEventListener('scroll', () => {
      if (!plVScroll.mounted || plVScroll.rafId) return;
      plVScroll.rafId = requestAnimationFrame(() => {
        plVScroll.rafId = 0;
        paintPluginVirtualWindow(false);
      });
    }, { passive: true });

    window.addEventListener('resize', () => {
      if (plVScroll.mounted && state.archSubTab === 'plugins') paintPluginVirtualWindow(true);
    }, { passive: true });

    listEl.addEventListener('click', async (e) => {
      const chip = e.target.closest('.pl-idx-chip');
      if (chip) {
        e.stopPropagation();
        copyLoadIndexPrefix(chip, chip.dataset.copyPrefix || '', chip.dataset.pluginName || '', chip.dataset.slotKind || 'esp');
        return;
      }

      const row = e.target.closest('.pl-row');
      if (!row || !state.loadOrderData) return;
      const pName = row.dataset.pluginName || '';
      const entries = (state.loadOrderData.entries || []).slice();
      const idx = entries.findIndex(x => x.name === pName);
      if (idx < 0) return;
      const entry = entries[idx];

      if (e.target.closest('.pl-lock-btn')) {
        e.stopPropagation();
        if (entry.isImplicit) return;
        const locked = entries.filter(x => !x.isImplicit && x.locked).map(x => x.name);
        const low = entry.name.toLowerCase();
        const exists = locked.some(x => x.toLowerCase() === low);
        const nextLocked = exists ? locked.filter(x => x.toLowerCase() !== low) : locked.concat([entry.name]);
        const r = await api('/api/load-order/locks', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, locked: nextLocked })
        });
        if (r && r.ok) {
          showToast(t(exists ? 'plugins.toast.unlocked' : 'plugins.toast.locked', { name: entry.name }));
          await loadPluginOrder(false);
        }
        return;
      }

      if (e.target.closest('.pl-chk-box')) {
        e.stopPropagation();
        if (entry.isImplicit) return;
        entries[idx] = Object.assign({}, entry, { enabled: !entry.enabled, unlisted: entry.unlisted && entry.enabled });
        await savePluginOrderFromEntries(entries);
        return;
      }

      const mv = e.target.closest('.pl-move-btn');
      if (mv) {
        e.stopPropagation();
        if (entry.isImplicit || entry.unlisted) return;
        const dir = Number(mv.dataset.dir);
        const target = idx + dir;
        if (target < 0 || target >= entries.length) return;
        if (entries[target].isImplicit || entries[target].unlisted) return;
        const moved = entries.splice(idx, 1)[0];
        entries.splice(target, 0, moved);
        await savePluginOrderFromEntries(entries);
      }
    });

    const clearPlDrag = () => {
      listEl.querySelectorAll('.pl-row.dragging, .pl-row.drag-over-top, .pl-row.drag-over-bottom')
        .forEach(el => el.classList.remove('dragging', 'drag-over-top', 'drag-over-bottom'));
    };

    listEl.addEventListener('dragstart', (e) => {
      const row = e.target.closest('.pl-row[draggable="true"]');
      if (!row) return;
      plDragName = row.dataset.pluginName || '';
      row.classList.add('dragging');
      if (e.dataTransfer) {
        e.dataTransfer.effectAllowed = 'move';
        e.dataTransfer.setData('text/plain', plDragName);
      }
    });
    listEl.addEventListener('dragover', (e) => {
      if (!plDragName) return;
      const row = e.target.closest('.pl-row[draggable="true"]');
      if (!row || row.dataset.pluginName === plDragName) return;
      e.preventDefault();
      clearPlDrag();
      const dragRow = listEl.querySelector(`.pl-row[data-plugin-name="${CSS.escape(plDragName)}"]`);
      if (dragRow) dragRow.classList.add('dragging');
      const rect = row.getBoundingClientRect();
      row.classList.add((e.clientY - rect.top) < rect.height / 2 ? 'drag-over-top' : 'drag-over-bottom');
    });
    listEl.addEventListener('drop', async (e) => {
      if (!plDragName || !state.loadOrderData) return;
      const row = e.target.closest('.pl-row[draggable="true"]');
      const fromName = plDragName;
      plDragName = '';
      clearPlDrag();
      if (!row || row.dataset.pluginName === fromName) return;
      e.preventDefault();
      const entries = (state.loadOrderData.entries || []).slice();
      const fromIdx = entries.findIndex(x => x.name === fromName);
      const toBase  = entries.findIndex(x => x.name === row.dataset.pluginName);
      if (fromIdx < 0 || toBase < 0 || entries[fromIdx].isImplicit || entries[toBase].isImplicit || entries[toBase].unlisted) return;
      const rect = row.getBoundingClientRect();
      const after = (e.clientY - rect.top) >= rect.height / 2;
      const item = entries.splice(fromIdx, 1)[0];
      let insertAt = entries.findIndex(x => x.name === row.dataset.pluginName);
      if (after) insertAt++;
      entries.splice(Math.max(0, insertAt), 0, item);
      await savePluginOrderFromEntries(entries);
    });
    listEl.addEventListener('dragend', () => {
      plDragName = '';
      clearPlDrag();
    });
  }

  function renderPluginTable() {
    bindPluginListDelegation();
    const listEl = document.getElementById('pluginList');
    const sumEl  = document.getElementById('archPluginsSummary');
    if (!listEl) return;
    const d = state.loadOrderData;
    if (!d) {
      plVScroll.items = [];
      plVScroll.totalH = 0;
      plVScroll.mounted = false;
      listEl.innerHTML = `<div class="loading-state">${escHtml(t('plugins.loading'))}</div>`;
      return;
    }

    const scheme = d.indexScheme || 'decimal';
    const isCreation = scheme.startsWith('creation_hex');
    const pills = [];
    if (isCreation) {
      const fullOver = d.fullLimit > 0 && d.fullCount > d.fullLimit;
      const fullWarn = d.fullLimit > 0 && !fullOver && d.fullCount >= Math.max(1, d.fullLimit - 10);
      const fCls = 'pl-sum-pill full' + (fullOver ? ' over' : fullWarn ? ' warn' : '');
      pills.push(`<span class="${fCls}">${escHtml(t('plugins.sum.full'))}: ${d.fullCount}/${d.fullLimit}</span>`);
      if (d.mediumLimit > 0) {
        pills.push(`<span class="pl-sum-pill med">${escHtml(t('plugins.sum.medium'))}: ${d.mediumCount}/${d.mediumLimit}</span>`);
      }
      if (d.lightLimit > 0) {
        pills.push(`<span class="pl-sum-pill esl">${escHtml(t('plugins.sum.esl'))}: ${d.lightCount}/${d.lightLimit}</span>`);
      }
      if (d.implicitCount > 0) {
        pills.push(`<span class="pl-sum-pill core">${escHtml(t('plugins.sum.base'))}: ${d.implicitCount}</span>`);
      }
      if (d.unlistedCount > 0) {
        pills.push(`<span class="pl-sum-pill new">${escHtml(t('plugins.sum.unlisted'))}: ${d.unlistedCount}</span>`);
      }
    } else {
      pills.push(`<span class="pl-sum-pill full">${escHtml(t('plugins.sum.active'))}: ${d.activeCount}/${(d.entries || []).length}</span>`);
    }
    const hintTxt = isCreation ? t('plugins.hint.copy') : t('plugins.hint.decimal');
    if (sumEl) {
      sumEl.innerHTML = pills.join('')
        + `<span class="pl-sum-hint">💡 ${escHtml(hintTxt)}</span>`
        + `<button type="button" class="pl-refresh-btn" id="btnRefreshPlugins" title="${escHtml(t('plugins.tip.refresh'))}">↻</button>`;
      const refBtn = document.getElementById('btnRefreshPlugins');
      if (refBtn) refBtn.onclick = () => loadPluginOrder(true);
    }

    const q = (state.search || '').trim().toLowerCase();
    const flt = state.pluginFilter || 'all';
    const entries = d.entries || [];
    const filtered = entries.filter(e => {
      if (flt === 'active' && !e.enabled) return false;
      if (flt === 'off' && e.enabled) return false;
      if (flt === 'full' && (!e.enabled || e.isLight || e.isMedium)) return false;
      if (flt === 'esl' && !e.isLight) return false;
      if (q) {
        const hitName = (e.name || '').toLowerCase().includes(q);
        const hitMod  = (e.sourceMod || '').toLowerCase().includes(q);
        const hitIdx  = (e.loadIndex || '').toLowerCase().includes(q) || (e.consolePrefix || '').toLowerCase().includes(q);
        if (!hitName && !hitMod && !hitIdx) return false;
      }
      return true;
    });

    if (!filtered.length) {
      plVScroll.items = [];
      plVScroll.totalH = 0;
      plVScroll.mounted = false;
      listEl.innerHTML = `<div class="loading-state">${escHtml(t('plugins.empty'))}</div>`;
      return;
    }

    const compact = document.body.classList.contains('density-compact');
    plVScroll.items = filtered;
    plVScroll.canReorder = !q && flt === 'all';
    plVScroll.rowH = compact ? 30 : 37;
    plVScroll.totalH = filtered.length * plVScroll.rowH;
    plVScroll.lastStart = -1;
    plVScroll.lastEnd = -1;
    if (!plVScroll.mounted || !listEl.querySelector('.pl-vscroll-stage')) {
      listEl.innerHTML = '<div class="pl-vscroll-stage"><div class="pl-vscroll-rows"></div></div>';
      plVScroll.mounted = true;
    }
    paintPluginVirtualWindow(true);
  }

  function paintPluginVirtualWindow(forceRepaint) {
    const listEl = document.getElementById('pluginList');
    if (!listEl || !plVScroll.mounted || !plVScroll.items.length) return;
    const stageEl = listEl.querySelector('.pl-vscroll-stage');
    const bodyEl  = listEl.querySelector('.pl-vscroll-rows');
    if (!stageEl || !bodyEl) return;

    const rowH = plVScroll.rowH || 37;
    const total = plVScroll.items.length;
    const viewH = listEl.clientHeight || 640;
    const scrollY = Math.max(0, Math.min(listEl.scrollTop, Math.max(0, plVScroll.totalH - viewH)));
    const overscan = 16;

    const start = Math.max(0, Math.floor(scrollY / rowH) - overscan);
    const end   = Math.min(total, Math.ceil((scrollY + viewH) / rowH) + overscan);
    if (!forceRepaint && start === plVScroll.lastStart && end === plVScroll.lastEnd) return;
    plVScroll.lastStart = start;
    plVScroll.lastEnd = end;

    if (forceRepaint) stageEl.style.height = plVScroll.totalH + 'px';
    bodyEl.style.transform = `translate3d(0, ${start * rowH}px, 0)`;

    const canReorder = plVScroll.canReorder;
    const flagLabelMap = {
      esm: 'ESM',
      esl: 'ESL',
      esp_fe: 'ESP-FE',
      esm_fe: 'ESM-FE',
      medium: 'MED',
      esp: 'ESP',
      module: 'MOD'
    };
    const coreLabel = t('plugins.badge.core');
    const missLabel = t('plugins.badge.missing');
    const newLabel  = t('plugins.badge.new');
    const tipCore   = t('plugins.tip.implicit');
    const tipMiss   = t('plugins.tip.missing');
    const tipNew    = t('plugins.tip.unlisted');
    const tipOvf    = t('plugins.tip.overflow');
    const tipLock   = t('plugins.tip.lock');
    const tipUnlock = t('plugins.tip.unlock');
    const tipRaise  = t('arch.tip.raise');
    const tipLower  = t('arch.tip.lower');
    const tipToggle = t('arch.tip.toggle');

    const rows = [];
    for (let i = start; i < end; i++) {
      const e = plVScroll.items[i];
      const movable = canReorder && !e.isImplicit && !e.unlisted;
      const rCls = 'pl-row'
        + (e.isImplicit ? ' is-implicit' : '')
        + (e.enabled ? '' : ' disabled')
        + (e.overflow ? ' is-overflow' : '');
      const ordHtml = movable
        ? `<button type="button" class="pl-move-btn" data-dir="-1" title="${escHtml(tipRaise)}">▲</button><span>${e.orderIndex}</span><button type="button" class="pl-move-btn" data-dir="1" title="${escHtml(tipLower)}">▼</button>`
        : `<span>${e.orderIndex}</span>`;
      const lockBtn = e.isImplicit
        ? ''
        : `<button type="button" class="pl-lock-btn ${e.locked ? 'locked' : ''}" title="${escHtml(e.locked ? tipUnlock : tipLock)}">${e.locked ? '🔒' : '🔓'}</button>`;
      const srcHtml = (e.sourceMod && e.sourceMod !== 'Base Game')
        ? `<span class="pl-src-mod" title="${escHtml(e.sourceMod)}">${escHtml(e.sourceMod)}</span>`
        : '';
      const warnHtml = e.missingOnDisk ? `<span class="pl-warn-tag" title="${escHtml(tipMiss)}">${escHtml(missLabel)}</span>` : '';
      const newHtml  = e.unlisted ? `<span class="pl-new-tag" title="${escHtml(tipNew)}">${escHtml(newLabel)}</span>` : '';

      const sk = e.slotKind || 'esp';
      const fLabel = flagLabelMap[sk] || 'ESP';
      const typeHtml = e.isImplicit
        ? `<span class="pl-flag-badge core" title="${escHtml(tipCore)}">${escHtml(coreLabel)}</span>`
        : `<span class="pl-flag-badge ${escHtml(sk)}"${e.isAutoEsl ? ' title="Auto-ESL (Engine Doctor)"' : ''}>${escHtml(fLabel)}</span>`;

      let idxHtml = '<span class="pl-idx-none">—</span>';
      if (e.enabled && e.loadIndex) {
        const isEsl = (sk === 'esl' || sk === 'esp_fe' || sk === 'esm_fe');
        const isMed = (sk === 'medium');
        const isDec = (sk === 'module');
        const iCls = 'pl-idx-chip' + (e.overflow ? ' ovf' : isEsl ? ' esl' : isMed ? ' med' : isDec ? ' dec' : '');
        const sample = formatConsoleSample(e.consolePrefix, sk);
        const iTip = e.overflow
          ? tipOvf
          : t('plugins.tip.copyId', { id: e.loadIndex, prefix: e.consolePrefix, sample });
        idxHtml = `<button type="button" class="${iCls}" data-copy-prefix="${escHtml(e.consolePrefix)}" data-plugin-name="${escHtml(e.name)}" data-slot-kind="${escHtml(sk)}" title="${escHtml(iTip)}">${escHtml(e.loadIndex)}</button>`;
      }

      const actHtml = e.isImplicit
        ? `<span class="pl-core-dot" title="${escHtml(tipCore)}">✓</span>`
        : `<div class="chk-box pl-chk-box ${e.enabled ? 'on' : ''}" title="${escHtml(tipToggle)}">${e.enabled ? '✓' : ''}</div>`;

      rows.push(`
        <div class="${rCls}" data-plugin-name="${escHtml(e.name)}"${movable ? ' draggable="true"' : ''}>
          <div class="pl-ord-cell">${ordHtml}</div>
          <div class="pl-name-cell">
            ${lockBtn}
            <span class="pl-filename" title="${escHtml(e.name)}">${escHtml(e.name)}</span>
            ${srcHtml}${newHtml}${warnHtml}
          </div>
          <div class="pl-type-cell">${typeHtml}</div>
          <div class="pl-idx-cell">${idxHtml}</div>
          <div class="pl-act-cell">${actHtml}</div>
        </div>`);
    }
    bodyEl.innerHTML = rows.join('');
  }

  document.querySelectorAll('#archSubtabs .arch-subtab').forEach(btn => {
    btn.addEventListener('click', () => switchArchSubTab(btn.dataset.atab));
  });
  document.querySelectorAll('.pl-filter-pill').forEach(p => {
    p.onclick = () => {
      state.pluginFilter = p.dataset.plFilter || 'all';
      document.querySelectorAll('.pl-filter-pill').forEach(x => x.classList.toggle('active', x === p));
      const plEl = document.getElementById('pluginList');
      if (plEl) plEl.scrollTop = 0;
      renderPluginTable();
    };
  });
  document.querySelectorAll('.filter-pill').forEach(p => {
    p.onclick = () => {
      state.filterMode = p.dataset.filter;
      document.querySelectorAll('.filter-pill').forEach(x => x.classList.toggle('active', x === p));
      const mEl = document.getElementById('modList');
      if (mEl) mEl.scrollTop = 0;
      renderModTable();
    };
  });

  function setSliceFilter(slice) {
    state.activeSlice = (state.activeSlice === slice) ? null : slice;
    document.querySelectorAll('.vfs-plate').forEach(p => p.classList.toggle('active', p.dataset.slice === state.activeSlice));
    const chip = document.getElementById('activeSliceChip');
    if (state.activeSlice) {
      document.getElementById('activeSliceLabel').textContent = t(`slice.${state.activeSlice}`);
      chip.classList.remove('hidden');
      if (state.view !== 'architect') switchView('architect');
      if (state.archSubTab !== 'mods') switchArchSubTab('mods');
    } else {
      chip.classList.add('hidden');
    }
    renderModTable();
  }
  document.querySelectorAll('.vfs-plate').forEach(pl => pl.onclick = () => setSliceFilter(pl.dataset.slice));
  document.getElementById('clearSliceBtn').onclick = () => setSliceFilter(null);

  // ---- LAUNCH CORE & VERIFY ACTIONS (with Pre-Launch Guard!) ----
  async function triggerLaunch(forceLaunch = false) {
    try {
      const res = await fetch('/api/launch', {
        method: 'POST',
        headers: { 'X-Stratum-Token': TOKEN, 'Content-Type': 'application/json' },
        body: JSON.stringify({ profileId: state.activeProfileId, forceLaunch: !!forceLaunch })
      });
      const data = await res.json().catch(() => ({}));
      if (!res.ok) {
        if (data.error === 'collection_installing') {
          showToast(L('⏳ Идёт скачивание или автонастройка коллекции — дождитесь завершения перед запуском!', '⏳ Collection download/autopilot is still running — please wait until it finishes!'));
          return;
        }
        if (data.error === 'se_missing') {
          const se = data.seName || 'Script Extender';
          const cnt = data.sePluginCount || 0;
          showToast(L(
            `⚠ Для сборки требуется ${se} (${cnt} DLL-плагинов). Установите ${se} на Главной или нажмите «Автонастройка»!`,
            `⚠ This profile requires ${se} (${cnt} DLL plugins). Install ${se} on Home or run Autopilot first!`
          ));
          if (typeof switchView === 'function') switchView('home');
          loadPreflight();
          return;
        }
        throw new Error(data.error || `HTTP ${res.status}`);
      }
      showToast(t('toast.launching'));
      pollTelemetry();
    } catch (e) {
      showToast(t('toast.launchFail', { err: e.message }));
    }
  }
  async function triggerStopLaunch() {
    try {
      await api('/api/launch/stop', { method: 'POST', body: '{}' });
      showToast(L('■ Запуск / процесс игры остановлен', '■ Launch / game process stopped'));
      pollTelemetry();
    } catch (e) {
      showToast(L(`Ошибка остановки: ${e.message}`, `Stop failed: ${e.message}`));
    }
  }
  document.getElementById('launchBtn').onclick = () => {
    const dock = document.getElementById('launchDock');
    const st = dock ? dock.dataset.state : 'standby';
    if (st === 'deploying' || st === 'active') {
      triggerStopLaunch();
    } else {
      triggerLaunch(false);
    }
  };

  async function triggerVerify() {
    try {
      await api('/api/verify', { method: 'POST', body: JSON.stringify({ profileId: state.activeProfileId }) });
      showToast(t('toast.verifyStart'));
      pollTelemetry();
    } catch (e) {
      showToast(t('toast.verifyFail', { err: e.message }));
    }
  }
  document.getElementById('integrityCard').onclick = triggerVerify;
  document.getElementById('wingDeployBtn').onclick = triggerVerify;
  document.getElementById('playerVerifyBtn').onclick = triggerVerify;
  document.getElementById('packRunAuditBtn').onclick = triggerVerify;
  document.getElementById('wingVfsBtn').onclick = () => { loadLayers(true); showToast(t('toast.vfsRefreshed')); };
  const railRef = document.getElementById('railRefresh');
  if (railRef) railRef.onclick = () => { loadLayers(true); showToast(t('toast.vfsRefreshed')); };

  // ---- TIME MACHINE SNAPSHOTS ----
  async function loadSnapshots() {
    const d = await api(`/api/snapshots?profileId=${encodeURIComponent(state.activeProfileId)}`);
    const el = document.getElementById('snapList');
    const snaps = d.snapshots || [];
    if (!snaps.length) {
      el.innerHTML = `<div class="loading-state">${t('tm.empty')}</div>`;
      return;
    }
    el.innerHTML = '';
    const restoreLbl = t('tm.btn.restore');
    snaps.forEach(s => {
      const card = document.createElement('div');
      card.className = 'snap-card';
      const metaStr = t('tm.cardMeta', { date: s.createdLocal, active: s.activeMods, total: s.totalMods, id: s.id });
      card.innerHTML = `
        <div>
          <strong style="color:#ecfeff">${s.label}</strong>
          <div style="font-size:11px;color:#8b9bb4;margin-top:3px">${metaStr}</div>
        </div>
        <button class="action-btn cyan small">${restoreLbl}</button>
      `;
      card.querySelector('button').onclick = async () => {
        await api('/api/snapshots/restore', { method: 'POST', body: JSON.stringify({ profileId: state.activeProfileId, id: s.id }) });
        showToast(t('toast.snapRestored', { label: s.label }));
        await loadLayers(true);
      };
      el.appendChild(card);
    });
  }

  async function captureSnapshot() {
    const input = document.getElementById('snapLabelInput');
    const label = (input && input.value.trim()) ? input.value.trim() : '';
    const r = await api('/api/snapshots/create', { method: 'POST', body: JSON.stringify({ profileId: state.activeProfileId, label }) });
    if (r.ok) {
      if (input) input.value = '';
      showToast(t('toast.snapCreated', { id: r.id }));
      if (state.view === 'timemachine') loadSnapshots();
    }
  }
  document.getElementById('createSnapBtn').onclick = captureSnapshot;
  document.getElementById('playerSnapBtn').onclick = captureSnapshot;

  // ---- CRASH RADAR v2 (Modular Multi-Engine + VFS Attribution + Copy Diagnosis) ----
  function copyTextToClipboard(text) {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      return navigator.clipboard.writeText(text);
    }
    const ta = document.createElement('textarea');
    ta.value = text;
    document.body.appendChild(ta);
    ta.select();
    document.execCommand('copy');
    document.body.removeChild(ta);
    return Promise.resolve();
  }

  function renderCrashFindings(findings) {
    const el = document.getElementById('crashList');
    if (!findings || !findings.length) {
      el.innerHTML = `<div class="loading-state">${t('crash.empty')}</div>`;
      return;
    }
    el.innerHTML = '';
    findings.forEach(f => {
      const card = document.createElement('div');
      card.className = `crash-card ${f.severity || 'ok'}`;

      const diagKey = `crash.diag.${f.diagnosisCode || f.code || ''}`;
      const diagTranslated = i18n.t(diagKey);
      const hasDiagAdvice = (diagTranslated !== diagKey);
      const summary = (f.code && i18n.t(`crash.code.${f.code}`) !== `crash.code.${f.code}`)
        ? t(`crash.code.${f.code}`)
        : (f.summary || f.exceptionCode || '');

      const hasCulprit = (typeof f.culpritModIndex === 'number' && f.culpritModIndex >= 0 && f.culpritModName);
      let culpritHtml = '';
      if (f.severity !== 'ok') {
        if (hasCulprit) {
          const zoneBadge = f.culpritIsFork
            ? `<span class="fork-tag">${t('fork.badge')}</span>`
            : `<span class="mod-tag">BASE PACK</span>`;
          const shaShort = f.culpritFileSha256 ? `SHA-256: ${f.culpritFileSha256.slice(0, 16)}…` : '';
          culpritHtml = `
            <div class="culprit-box ${f.culpritIsFork ? 'culprit-fork' : ''}">
              <div class="culprit-top">
                <span class="culprit-lbl">${t('crash.culprit.label')}</span>
                <strong>${f.culpritModName}</strong>
                ${zoneBadge}
                <span class="crash-pill">#${f.culpritPriority}</span>
              </div>
              <div class="culprit-meta">${f.culpritFileRel || ''} ${shaShort ? '• ' + shaShort : ''}</div>
            </div>
          `;
        } else {
          culpritHtml = `
            <div class="culprit-box culprit-none">
              <div class="culprit-top">
                <span class="culprit-lbl">${t('crash.culprit.label')}</span>
                <span>${t('crash.culprit.unattributed')}</span>
              </div>
            </div>
          `;
        }
      }

      const diagBox = hasDiagAdvice ? `<div class="crash-diag-note">${diagTranslated}</div>` : '';
      const pillCls = f.severity === 'critical' ? 'crit' : (f.severity === 'ok' ? 'ok' : '');
      const actionsHtml = (f.severity !== 'ok') ? `
        <div class="crash-actions">
          ${f.compactReport ? `<button class="action-btn cyan small btn-copy-diag">${t('crash.btn.copyDiag')}</button>` : ''}
          ${hasCulprit ? `<button class="action-btn ghost small btn-jump-mod">${t('crash.btn.jumpMod')}</button>` : ''}
          ${hasCulprit ? `<button class="action-btn amber small btn-disable-mod">${t('crash.btn.disableMod')}</button>` : ''}
        </div>
      ` : '';

      card.innerHTML = `
        <div class="crash-head-row">
          <div class="crash-badges">
            <strong>${f.source || 'Analyzer'}</strong>
            ${f.parserId ? `<span class="crash-pill">${f.parserId}</span>` : ''}
            ${f.engine ? `<span class="crash-pill">${f.engine}</span>` : ''}
          </div>
          <span class="crash-pill ${pillCls}">${f.severity || 'ok'}</span>
        </div>
        <div style="font-size:12px;color:#cbd5e1;margin-top:4px">${summary}</div>
        ${culpritHtml}
        ${diagBox}
        ${actionsHtml}
        <pre class="crash-pre">${(f.detail || '').replace(/</g, '&lt;')}</pre>
      `;

      const copyBtn = card.querySelector('.btn-copy-diag');
      if (copyBtn) {
        copyBtn.onclick = () => copyTextToClipboard(f.compactReport).then(() => showToast(t('crash.toast.copied')));
      }
      const jumpBtn = card.querySelector('.btn-jump-mod');
      if (jumpBtn && hasCulprit) {
        jumpBtn.onclick = () => {
          state.search = '';
          state.filterMode = 'all';
          state.activeSlice = null;
          document.getElementById('modSearch').value = '';
          document.getElementById('activeSliceChip').classList.add('hidden');
          document.querySelectorAll('.filter-pill').forEach(x => x.classList.toggle('active', x.dataset.filter === 'all'));
          switchView('architect');
          openConflictDrawer(f.culpritModIndex);
        };
      }
      const disBtn = card.querySelector('.btn-disable-mod');
      if (disBtn && hasCulprit) {
        disBtn.onclick = async () => {
          await api('/api/mod/toggle', {
            method: 'POST',
            body: JSON.stringify({ profileId: state.activeProfileId, index: f.culpritModIndex })
          });
          showToast(t('toast.disabled', { name: f.culpritModName }));
          await loadLayers(true);
          await loadCrashes();
        };
      }
      el.appendChild(card);
    });
  }

  async function loadCrashes() {
    const d = await api(`/api/crashes?profileId=${encodeURIComponent(state.activeProfileId)}`);
    const stLabel = t(`crash.status.${d.status || 'CLEAN'}`);
    document.getElementById('crashSummary').textContent = t('crash.summary', { count: d.f4sePluginsLoaded, status: stLabel });

    const sessEl = document.getElementById('crashSessionStrip');
    if (sessEl) {
      if (d.session && d.session.present) {
        sessEl.textContent = t('crash.session.line', {
          clean: d.session.cleanBase ? 'ON' : 'OFF',
          fork: d.session.userForkActiveCount,
          rebuild: d.session.forkOverwriteNeedsRebuild ? 'YES' : 'NO'
        });
        sessEl.classList.remove('hidden');
      } else {
        sessEl.classList.add('hidden');
      }
    }
    renderCrashFindings(d.findings || []);
  }
  document.getElementById('refreshCrashBtn').onclick = loadCrashes;

  document.getElementById('togglePasteCrashBtn').onclick = () => {
    document.getElementById('crashPasteBox').classList.toggle('hidden');
  };
  document.getElementById('runPasteCrashBtn').onclick = async () => {
    const content = (document.getElementById('crashPasteInput').value || '').trim();
    if (!content) return;
    const r = await api('/api/crashes/analyze-text', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId, fileName: 'pasted-crash.log', content })
    });
    if (r.ok && r.finding) {
      renderCrashFindings([r.finding]);
    } else {
      showToast(t('crash.toast.pasteFail'));
    }
  };

  // ---- MULTI-ENGINE DISCOVERY, DYNAMIC GAME RAIL & QUICK '+' PICKER ----
  const ENGINE_RAIL_GLYPHS = {
    fallout4: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7"><circle cx="12" cy="12" r="9"/><path d="M12 12L8 6.5A7 7 0 0 1 16 6.5L12 12ZM12 12L18.5 14A7 7 0 0 1 14 18.5L12 12ZM12 12L5.5 14A7 7 0 0 0 10 18.5L12 12Z" fill="currentColor" opacity="0.22"/><circle cx="12" cy="12" r="2" fill="currentColor"/></svg>`,
    skyrimse: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><path d="M12 2L19 12L12 22L5 12L12 2Z"/><path d="M12 6L15.5 12L12 18L8.5 12L12 6Z" opacity="0.5"/></svg>`,
    cyberpunk2077: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><path d="M4 7L12 3L20 7V17L12 21L4 17V7Z"/><path d="M8.5 10.5H15.5M10 14.5H14" stroke-linecap="round"/><circle cx="12" cy="10.5" r="1.2" fill="currentColor"/></svg>`,
    bg3: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><polygon points="12,2 21,7.5 21,16.5 12,22 3,16.5 3,7.5"/><path d="M12 2L17 12L12 22L7 12L12 2Z" opacity="0.48"/></svg>`,
    starfield: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><circle cx="12" cy="12" r="8.5" opacity="0.55"/><path d="M12 3.5L13.8 10.2L20.5 12L13.8 13.8L12 20.5L10.2 13.8L3.5 12L10.2 10.2L12 3.5Z" fill="currentColor" opacity="0.22"/><path d="M12 3.5L13.8 10.2L20.5 12L13.8 13.8L12 20.5L10.2 13.8L3.5 12L10.2 10.2L12 3.5Z"/></svg>`,
    falloutnv: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><circle cx="12" cy="12" r="9"/><path d="M12 5.2L13.9 9.7L18.8 10.1L15 13.3L16.2 18.1L12 15.5L7.8 18.1L9 13.3L5.2 10.1L10.1 9.7L12 5.2Z" fill="currentColor" opacity="0.2"/></svg>`,
    witcher3: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"><path d="M5 19L19 5M15 5H19V9"/><path d="M19 19L5 5M9 5H5V9" opacity="0.7"/><path d="M12 14L9 19H15L12 14Z" fill="currentColor" opacity="0.25"/></svg>`,
    stalker2: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6"><circle cx="12" cy="12" r="9" stroke-dasharray="3 2.5"/><circle cx="12" cy="12" r="5"/><circle cx="12" cy="12" r="1.8" fill="currentColor"/></svg>`,
    stardewvalley: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="round"><path d="M12 3L14.7 8.7L21 9.5L16.3 13.8L17.6 20L12 17L6.4 20L7.7 13.8L3 9.5L9.3 8.7L12 3Z" fill="currentColor" opacity="0.2"/></svg>`,
    bannerlord: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="round"><path d="M12 3L19 6V12.5C19 16.8 15.8 19.8 12 21.2C8.2 19.8 5 16.8 5 12.5V6L12 3Z" fill="currentColor" opacity="0.18"/><path d="M12 7V17M8.5 11H15.5"/></svg>`,
    oblivionremastered: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round"><path d="M6.5 20V11C6.5 6.8 9 4 12 4C15 4 17.5 6.8 17.5 11V20"/><path d="M12 9V17.5"/><circle cx="12" cy="7.5" r="1.2" fill="currentColor"/></svg>`,
    hogwartslegacy: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M13.5 3L6.5 13H12L10.5 21L17.5 11H12L13.5 3Z" fill="currentColor" opacity="0.2"/></svg>`,
    kcd2: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M12 3L18 7V13C18 16.5 15.4 19.3 12 20.5C8.6 19.3 6 16.5 6 13V7L12 3Z"/><path d="M9 11H15M12 8V16"/></svg>`,
    eldenring: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5"><circle cx="12" cy="9.5" r="5"/><circle cx="9.2" cy="14" r="5" opacity="0.82"/><circle cx="14.8" cy="14" r="5" opacity="0.82"/><path d="M12 3.5V20.5" opacity="0.55"/></svg>`
  };

  const engineIconCache = new Map();     // engineId -> blobUrl | null
  const engineIconPending = new Set();   // in-flight fetches

  function clearEngineIconCache() {
    for (const url of engineIconCache.values()) {
      if (url) { try { URL.revokeObjectURL(url); } catch (_) {} }
    }
    engineIconCache.clear();
    engineIconPending.clear();
  }

  function requestEngineIcon(engineId, forceRefresh = false) {
    if (!engineId) return;
    if (!forceRefresh && (engineIconCache.has(engineId) || engineIconPending.has(engineId))) return;
    engineIconPending.add(engineId);
    const qs = `engineId=${encodeURIComponent(engineId)}${forceRefresh ? '&refresh=1' : ''}`;
    fetch(`/api/engines/icon?${qs}`, {
      headers: { 'X-Stratum-Token': TOKEN },
      cache: 'no-store'
    })
      .then(r => (r.ok ? r.blob() : null))
      .then(blob => {
        engineIconPending.delete(engineId);
        if (blob && blob.size > 16) {
          const prev = engineIconCache.get(engineId);
          if (prev) { try { URL.revokeObjectURL(prev); } catch (_) {} }
          engineIconCache.set(engineId, URL.createObjectURL(blob));
          renderGameRail();
          if (state.gamePickerOpen) renderGamePickerList();
          if (state.view === 'engines') renderEnginesView();
        } else {
          engineIconCache.set(engineId, null);
        }
      })
      .catch(() => {
        engineIconPending.delete(engineId);
        engineIconCache.set(engineId, null);
      });
  }

  function getEngineVisualHtml(g, profCnt, sizeClass) {
    const eid = g.engineId;
    const cachedUrl = engineIconCache.get(eid);
    if (cachedUrl) {
      return `<img class="engine-real-icon ${sizeClass}" src="${cachedUrl}" alt="" draggable="false" />`;
    }
    if ((g.detected || profCnt > 0) && !engineIconCache.has(eid)) {
      requestEngineIcon(eid, false);
    }
    return getEngineGlyphHtml(eid, g.shortTag);
  }

  function getEngineGlyphHtml(engineId, shortTag) {
    if (ENGINE_RAIL_GLYPHS[engineId]) return ENGINE_RAIL_GLYPHS[engineId];
    const tag = (shortTag || engineId || 'G').toUpperCase().slice(0, 4);
    return `<span class="rail-tag">${escHtml(tag)}</span>`;
  }

  function getRailPinnedIds() {
    try { return JSON.parse(localStorage.getItem('stratum_rail_pinned') || '[]'); } catch (_) { return []; }
  }
  function saveRailPinnedIds(arr) {
    try { localStorage.setItem('stratum_rail_pinned', JSON.stringify(arr)); } catch (_) {}
  }
  function getRailHiddenIds() {
    try { return JSON.parse(localStorage.getItem('stratum_rail_hidden') || '[]'); } catch (_) { return []; }
  }
  function saveRailHiddenIds(arr) {
    try { localStorage.setItem('stratum_rail_hidden', JSON.stringify(arr)); } catch (_) {}
  }

  function getUnifiedEngineCatalog() {
    const map = new Map();
    state.engines.forEach(g => map.set(g.engineId, g));
    state.profiles.forEach(p => {
      if (p.engineId && !map.has(p.engineId)) {
        map.set(p.engineId, {
          engineId: p.engineId,
          displayName: p.gameName || p.gameTag || p.engineId,
          shortTag: p.gameTag || p.engineId.toUpperCase().slice(0, 4),
          engineFamily: '',
          detected: true,
          isFlagship: false
        });
      }
    });
    return Array.from(map.values());
  }

  function isEngineOnRail(g, activeEng, pinnedSet, hiddenSet, profCount) {
    if (g.engineId === activeEng) return true;
    if (pinnedSet.has(g.engineId)) return true;
    if ((profCount > 0 || g.detected) && !hiddenSet.has(g.engineId)) return true;
    return false;
  }

  function showRailTooltip(anchorEl, title, metaHtml) {
    const tip = document.getElementById('railTooltip');
    if (!tip || !anchorEl || state.gamePickerOpen) return;
    const rect = anchorEl.getBoundingClientRect();
    const cy = Math.max(42, Math.min(window.innerHeight - 42, rect.top + rect.height / 2));
    tip.innerHTML = `<div class="rail-tooltip-name">${escHtml(title)}</div>${metaHtml ? `<div class="rail-tooltip-meta">${metaHtml}</div>` : ''}`;
    tip.style.left = `${Math.round(rect.right + 10)}px`;
    tip.style.top = `${Math.round(cy)}px`;
    tip.classList.remove('hidden');
  }
  function hideRailTooltip() {
    const tip = document.getElementById('railTooltip');
    if (tip) tip.classList.add('hidden');
  }

  function activateEngineFromRail(eid, allowCycle = true) {
    hideRailTooltip();
    let matches = state.profiles.filter(p => p.engineId === eid);
    if (!matches.length) {
      // If tabs for this game were closed earlier, automatically reopen the first one!
      const hiddenMatches = (state.allProfiles || []).filter(p => p.engineId === eid);
      if (hiddenMatches.length) {
        switchToProfile(hiddenMatches[0].id, true);
        if (state.view === 'engines') {
          switchView(state.mode === 'player' ? 'player' : 'architect');
        }
        return;
      }
    }
    if (matches.length) {
      state.highlightEngineId = null;
      const curIdx = matches.findIndex(p => p.id === state.activeProfileId);
      let target = matches[0];
      if (curIdx >= 0) {
        if (allowCycle && state.view !== 'engines' && matches.length > 1) {
          target = matches[(curIdx + 1) % matches.length];
        } else {
          target = matches[curIdx];
        }
      }
      const changed = (state.activeProfileId !== target.id);
      if (changed) {
        state.activeProfileId = target.id;
        saveLastProfile(target.id);
        state.selectedModIdx = null;
        document.getElementById('conflictDrawer').classList.add('hidden');
        resetTranslationsForProfileSwitch();
        renderProfileTabs();
        syncTranslationsHeader();
        loadLayers(false);
      }
      if (state.view === 'engines') {
        switchView(state.mode === 'player' ? 'player' : 'architect');
      } else {
        renderGameRail();
      }
    } else {
      state.highlightEngineId = eid;
      switchView('engines');
    }
  }

  function renderGameRail() {
    const list = document.getElementById('gameRailList');
    const addBtn = document.getElementById('railAddGameBtn');
    if (!list) return;

    const activeProf = state.profiles.find(p => p.id === state.activeProfileId);
    const activeEng = activeProf ? activeProf.engineId : (state.profiles[0] ? state.profiles[0].engineId : 'fallout4');
    const pinnedSet = new Set(getRailPinnedIds());
    const hiddenSet = new Set(getRailHiddenIds());
    const catalog = getUnifiedEngineCatalog();

    // Preserve first-appearance profile order so top active collections stay right at the top of the rail
    const profOrder = new Map();
    const profCounts = new Map();
    state.profiles.forEach((p, idx) => {
      if (!p.engineId) return;
      if (!profOrder.has(p.engineId)) profOrder.set(p.engineId, idx);
      profCounts.set(p.engineId, (profCounts.get(p.engineId) || 0) + 1);
    });

    const visible = catalog.filter(g => isEngineOnRail(g, activeEng, pinnedSet, hiddenSet, profCounts.get(g.engineId) || 0));
    visible.sort((a, b) => {
      const pa = profCounts.get(a.engineId) || 0;
      const pb = profCounts.get(b.engineId) || 0;
      const rankA = pa > 0 ? 0 : (a.detected ? 1 : 2);
      const rankB = pb > 0 ? 0 : (b.detected ? 1 : 2);
      if (rankA !== rankB) return rankA - rankB;
      if (rankA === 0) return (profOrder.get(a.engineId) ?? 999) - (profOrder.get(b.engineId) ?? 999);
      return (a.displayName || '').localeCompare(b.displayName || '');
    });

    list.innerHTML = '';
    visible.forEach(g => {
      const eid = g.engineId;
      const profCnt = profCounts.get(eid) || 0;
      const isDet = Boolean(g.detected);
      const isAct = (state.view !== 'engines') && (eid === activeEng);

      const btn = document.createElement('button');
      btn.className = 'rail-icon'
        + (isAct ? ' active' : '')
        + (!isDet && profCnt === 0 ? ' muted' : '');
      btn.dataset.engine = eid;
      btn.setAttribute('role', 'listitem');
      btn.setAttribute('aria-label', g.displayName || eid);
      btn.innerHTML = `
        <span class="detected-dot${isDet ? '' : ' hidden'}"></span>
        ${getEngineVisualHtml(g, profCnt, 'rail-sz')}
        ${profCnt > 1 ? `<span class="rail-prof-badge">${profCnt}</span>` : ''}
      `;

      const metaParts = [];
      if (profCnt > 0) metaParts.push(`<span class="rt-cyan">${escHtml(t('rail.tip.profiles', { count: profCnt }))}</span>`);
      if (isDet) metaParts.push(`<span class="rt-ok">${escHtml(t('rail.tip.installed'))}</span>`);
      else if (profCnt === 0) metaParts.push(escHtml(t('rail.tip.pinned')));
      const metaHtml = metaParts.join(' • ');

      btn.onmouseenter = () => showRailTooltip(btn, g.displayName || eid, metaHtml);
      btn.onmouseleave = hideRailTooltip;
      btn.onclick = () => {
        if (state.gamePickerOpen) closeGamePicker();
        activateEngineFromRail(eid, true);
      };
      list.appendChild(btn);
    });

    if (addBtn) {
      addBtn.classList.toggle('open', state.gamePickerOpen);
      addBtn.classList.toggle('active', !state.gamePickerOpen && state.view === 'engines');
      addBtn.setAttribute('aria-expanded', state.gamePickerOpen ? 'true' : 'false');
    }
  }

  function syncGameRailActive() {
    renderGameRail();
  }

  function toggleRailPin(g) {
    const activeProf = state.profiles.find(p => p.id === state.activeProfileId);
    const activeEng = activeProf ? activeProf.engineId : '';
    const pinned = getRailPinnedIds();
    const hidden = getRailHiddenIds();
    const profCnt = state.profiles.filter(p => p.engineId === g.engineId).length;
    const onRail = isEngineOnRail(g, activeEng, new Set(pinned), new Set(hidden), profCnt);

    if (onRail) {
      if (g.engineId === activeEng) {
        showToast(t('rail.picker.activeLocked'));
        return;
      }
      const nextPinned = pinned.filter(id => id !== g.engineId);
      const nextHidden = hidden.slice();
      if ((g.detected || profCnt > 0) && !nextHidden.includes(g.engineId)) {
        nextHidden.push(g.engineId);
      }
      saveRailPinnedIds(nextPinned);
      saveRailHiddenIds(nextHidden);
      showToast(t('rail.picker.unpinned', { game: g.displayName || g.engineId }));
    } else {
      const nextPinned = pinned.includes(g.engineId) ? pinned : [...pinned, g.engineId];
      const nextHidden = hidden.filter(id => id !== g.engineId);
      saveRailPinnedIds(nextPinned);
      saveRailHiddenIds(nextHidden);
      showToast(t('rail.picker.pinned', { game: g.displayName || g.engineId }));
    }
    renderGameRail();
    renderGamePickerList();
  }

  function renderGamePickerList() {
    const listEl = document.getElementById('gamePickerList');
    const countEl = document.getElementById('gpCountPill');
    if (!listEl) return;

    const catalog = getUnifiedEngineCatalog();
    const detTotal = catalog.filter(g => g.detected).length;
    if (countEl) {
      countEl.textContent = `${detTotal} / ${catalog.length}`;
    }

    const activeProf = state.profiles.find(p => p.id === state.activeProfileId);
    const activeEng = activeProf ? activeProf.engineId : '';
    const pinnedSet = new Set(getRailPinnedIds());
    const hiddenSet = new Set(getRailHiddenIds());
    const q = (state.gamePickerSearch || '').trim().toLowerCase();

    const rows = catalog.filter(g => {
      const profCnt = state.profiles.filter(p => p.engineId === g.engineId).length;
      const onRail = isEngineOnRail(g, activeEng, pinnedSet, hiddenSet, profCnt);
      if (state.gamePickerFilter === 'detected' && !g.detected && profCnt === 0) return false;
      if (state.gamePickerFilter === 'pinned' && !onRail) return false;
      if (q) {
        const hay = `${g.displayName || ''} ${g.shortTag || ''} ${g.engineId || ''} ${g.engineFamily || ''}`.toLowerCase();
        if (!hay.includes(q)) return false;
      }
      return true;
    });

    rows.sort((a, b) => {
      const actA = a.engineId === activeEng ? 0 : 1;
      const actB = b.engineId === activeEng ? 0 : 1;
      if (actA !== actB) return actA - actB;
      const pa = state.profiles.filter(p => p.engineId === a.engineId).length > 0 ? 0 : 1;
      const pb = state.profiles.filter(p => p.engineId === b.engineId).length > 0 ? 0 : 1;
      if (pa !== pb) return pa - pb;
      const da = a.detected ? 0 : 1;
      const db = b.detected ? 0 : 1;
      if (da !== db) return da - db;
      const fa = a.isFlagship ? 0 : 1;
      const fb = b.isFlagship ? 0 : 1;
      if (fa !== fb) return fa - fb;
      return (a.displayName || '').localeCompare(b.displayName || '');
    });

    listEl.innerHTML = '';
    if (!rows.length) {
      listEl.innerHTML = `<div class="gp-empty">${escHtml(t('rail.picker.empty'))}</div>`;
      return;
    }

    rows.forEach(g => {
      const matchingProfs = state.profiles.filter(p => p.engineId === g.engineId);
      const profCnt = matchingProfs.length;
      const onRail = isEngineOnRail(g, activeEng, pinnedSet, hiddenSet, profCnt);
      const isAct = g.engineId === activeEng;

      const row = document.createElement('div');
      row.className = 'gp-row' + (isAct ? ' active' : '') + (g.detected ? ' detected' : '');

      const subParts = [];
      if (profCnt > 0) subParts.push(`<span class="gp-st-prof">${escHtml(t('rail.tip.profiles', { count: profCnt }))}</span>`);
      if (g.detected) subParts.push(`<span class="gp-st-ok">✓ ${escHtml(g.storefront || t('rail.tip.installed'))}</span>`);
      else subParts.push(escHtml(g.engineFamily || t('engines.notDetected')));

      let actHtml = '';
      if (profCnt > 0) {
        actHtml = `<button class="gp-act-btn btn-gp-go">${escHtml(t('rail.picker.btnOpen'))}</button>`;
      } else if (g.detected) {
        actHtml = `<button class="gp-act-btn emerald btn-gp-create">${escHtml(t('rail.picker.btnCreate'))}</button>`;
      } else {
        actHtml = `<button class="gp-act-btn ghost btn-gp-browse">${escHtml(t('rail.picker.btnFolder'))}</button>`;
      }

      const pinTitle = onRail ? t('rail.picker.unpinTip') : t('rail.picker.pinTip');

      row.innerHTML = `
        <div class="gp-row-ic">
          ${g.detected ? '<span class="gp-det-dot"></span>' : ''}
          ${getEngineVisualHtml(g, profCnt, 'picker-sz')}
        </div>
        <div class="gp-row-info">
          <div class="gp-row-name">${escHtml(g.displayName || g.engineId)}</div>
          <div class="gp-row-sub">${subParts.join(' • ')}</div>
        </div>
        <div class="gp-row-actions">
          ${actHtml}
          <button class="gp-pin-btn${onRail ? ' pinned' : ''}" title="${escHtml(pinTitle)}" aria-label="${escHtml(pinTitle)}">📌</button>
        </div>
      `;

      const runPrimary = async () => {
        if (profCnt > 0) {
          closeGamePicker();
          activateEngineFromRail(g.engineId, false);
        } else if (g.detected && g.installDir) {
          closeGamePicker();
          const slug = `${g.engineId}_${Date.now().toString().slice(-4)}`;
          await createIsolatedEngineProfile(g.engineId, g.installDir, slug);
        } else {
          try {
            const picked = await api('/api/fork/browse', { method: 'POST' });
            if (picked.ok && picked.path) {
              closeGamePicker();
              const slug = `${g.engineId}_${Date.now().toString().slice(-4)}`;
              await createIsolatedEngineProfile(g.engineId, picked.path, slug);
            }
          } catch (_) {}
        }
      };

      row.onclick = (e) => {
        if (e.target && e.target.closest('.gp-pin-btn')) return;
        runPrimary();
      };
      const pinBtn = row.querySelector('.gp-pin-btn');
      if (pinBtn) {
        pinBtn.onclick = (e) => {
          e.stopPropagation();
          toggleRailPin(g);
        };
      }
      listEl.appendChild(row);
    });
  }

  function openGamePicker() {
    hideRailTooltip();
    state.gamePickerOpen = true;
    const pop = document.getElementById('gamePickerPopover');
    const bg  = document.getElementById('gamePickerBackdrop');
    if (pop) pop.classList.remove('hidden');
    if (bg)  bg.classList.remove('hidden');
    renderGameRail();
    renderGamePickerList();
    if (!state.engines.length) loadEngines(false);
    const inp = document.getElementById('gamePickerSearch');
    if (inp) {
      inp.value = state.gamePickerSearch;
      setTimeout(() => { inp.focus(); inp.select(); }, 30);
    }
  }

  function closeGamePicker() {
    if (!state.gamePickerOpen) return;
    state.gamePickerOpen = false;
    const pop = document.getElementById('gamePickerPopover');
    const bg  = document.getElementById('gamePickerBackdrop');
    if (pop) pop.classList.add('hidden');
    if (bg)  bg.classList.add('hidden');
    renderGameRail();
  }

  function toggleGamePicker() {
    if (state.gamePickerOpen) closeGamePicker();
    else openGamePicker();
  }

  async function createIsolatedEngineProfile(engineId, gameDir, suggestedName) {
    try {
      const r = await api('/api/engines/create-profile', {
        method: 'POST',
        body: JSON.stringify({ engineId, gameDir, profileName: suggestedName || '' })
      });
      if (r.ok && r.profileId) {
        showToast(t('engines.toast.created', { game: r.displayName || engineId }));
        // Ensure newly created game isn't hidden from the rail
        const hid = getRailHiddenIds().filter(id => id !== engineId);
        saveRailHiddenIds(hid);
        await loadProfiles();
        state.activeProfileId = r.profileId;
        saveLastProfile(r.profileId);
        resetTranslationsForProfileSwitch();
        renderProfileTabs();
        syncTranslationsHeader();
        await loadLayers(true);
        await loadEngines(false);
        switchView(state.mode === 'player' ? 'player' : 'architect');
      } else {
        showToast(t('engines.toast.invalidDir'));
      }
    } catch (_) {
      showToast(t('engines.toast.invalidDir'));
    }
  }

  function renderEnginesView() {
    const container = document.getElementById('enginesContainer');
    const kpi = document.getElementById('enginesKpiPill');
    if (!container) return;
    const meta = state.enginesMeta || {};
    if (kpi) {
      kpi.textContent = t('engines.kpi', {
        detected: meta.detectedCount || 0,
        total: meta.totalCount || state.engines.length
      });
    }
    if (!state.engines.length) {
      container.innerHTML = `<div class="loading-state">${t('engines.scanning')}</div>`;
      return;
    }

    const flagships = state.engines.filter(g => g.isFlagship);
    const catalog   = state.engines.filter(g => !g.isFlagship);

    const buildCard = (g) => {
      const card = document.createElement('div');
      card.className = 'engine-card'
        + (g.isFlagship ? '' : ' catalog-card')
        + (g.detected ? ' detected' : '')
        + (state.highlightEngineId === g.engineId ? ' highlight' : '');
      card.dataset.engineCard = g.engineId;

      const statusHtml = g.detected
        ? `<span class="engine-status found">✓ ${g.storefront || 'PC'}${g.exeVersion ? ' • v' + g.exeVersion : ''}</span>`
        : `<span class="engine-status missing">${t('engines.notDetected')}</span>`;

      const mountTxt = g.modsMountRel ? `\\${g.modsMountRel}` : t('engines.mountRoot');
      const seTxt = g.scriptExtenderName
        ? `<span class="engine-spec-pill ${g.scriptExtenderFound ? 'se-ok' : ''}">${g.scriptExtenderName}${g.scriptExtenderFound ? ' ✓' : ''}</span>`
        : '';

      const matchingProfs = state.profiles.filter(p => p.engineId === g.engineId);
      const openProfBtnHtml = matchingProfs.length
        ? `<button class="action-btn cyan small btn-eng-open">${t('engines.btn.openProfile', { count: matchingProfs.length })}</button>`
        : '';
      const createBtnHtml = g.detected
        ? `<button class="action-btn emerald small btn-eng-create">${t('engines.btn.createAuto')}</button>`
        : '';
      const browseBtnHtml = `<button class="action-btn ghost small btn-eng-browse">${g.detected ? t('engines.btn.addCopy') : t('engines.btn.pickFolder')}</button>`;
      const copies = Array.isArray(g.installations) ? g.installations : [];
      const copiesHtml = copies.length > 1
        ? `<div class="engine-copies">${copies.map((cp, ci) => `
            <div class="engine-copy-row">
              <div class="engine-copy-info">
                <span class="engine-copy-ver">${cp.exeVersion ? 'v' + escHtml(cp.exeVersion) : escHtml(cp.storefront || 'PC')}</span>
                <span class="engine-copy-path" title="${escHtml(cp.path)}">${escHtml(cp.path)}</span>
              </div>
              <div class="engine-copy-acts">
                ${cp.profileCount > 0 ? `<span class="engine-copy-cnt">${cp.profileCount}</span>` : ''}
                <button class="engine-copy-btn btn-copy-create" data-copy-idx="${ci}" title="${t('engines.btn.createOnCopy')}">+ ${t('engines.btn.copyProfile')}</button>
                ${cp.removable ? `<button class="engine-copy-btn danger btn-copy-rem" data-copy-idx="${ci}" title="${t('engines.btn.removeCopy')}">✕</button>` : ''}
              </div>
            </div>
          `).join('')}</div>`
        : (g.detected && g.installDir ? `<div class="engine-path" title="${escHtml(g.installDir)}">${escHtml(g.installDir)}</div>` : '');

      const cardHasRealIcon = Boolean(engineIconCache.get(g.engineId));
      const cardVisualHtml = (g.detected || matchingProfs.length > 0)
        ? (cardHasRealIcon
            ? `<span class="engine-card-ic">${getEngineVisualHtml(g, matchingProfs.length, 'card-sz')}</span>`
            : (() => { getEngineVisualHtml(g, matchingProfs.length, 'card-sz'); return `<span class="engine-tag">${g.shortTag}</span>`; })())
        : `<span class="engine-tag">${g.shortTag}</span>`;

      card.innerHTML = `
        <div class="engine-card-top">
          <div class="engine-id-wrap">
            ${cardVisualHtml}
            <div style="min-width:0">
              <div class="engine-name" title="${g.displayName}">${g.displayName}</div>
              <div class="engine-family">${g.engineFamily}</div>
            </div>
          </div>
          ${statusHtml}
        </div>
        <div class="engine-specs">
          ${seTxt}
          ${g.detected && g.storefront ? `<span class="engine-spec-pill">${g.storefront}</span>` : ''}
          ${matchingProfs.length ? `<span class="engine-spec-pill se-ok">${t('engines.btn.openProfile', { count: matchingProfs.length })}</span>` : ''}
        </div>
        ${copiesHtml}
        <div class="engine-actions">
          ${openProfBtnHtml}
          ${createBtnHtml}
          ${browseBtnHtml}
        </div>
      `;

      const openBtn = card.querySelector('.btn-eng-open');
      if (openBtn && matchingProfs.length) {
        openBtn.onclick = () => {
          state.activeProfileId = matchingProfs[0].id;
          state.selectedModIdx = null;
          renderProfileTabs();
          loadLayers(false);
          switchView(state.mode === 'player' ? 'player' : 'architect');
        };
      }
      const createBtn = card.querySelector('.btn-eng-create');
      if (createBtn) {
        createBtn.onclick = () => {
          const slug = `${g.engineId}_${Date.now().toString().slice(-4)}`;
          createIsolatedEngineProfile(g.engineId, g.installDir, slug);
        };
      }
      card.querySelectorAll('.btn-copy-create').forEach(btn => {
        btn.onclick = () => {
          const ci = Number(btn.dataset.copyIdx);
          const cp = copies[ci];
          if (!cp || !cp.path) return;
          const slug = `${g.engineId}_${Date.now().toString().slice(-4)}`;
          createIsolatedEngineProfile(g.engineId, cp.path, slug);
        };
      });
      card.querySelectorAll('.btn-copy-rem').forEach(btn => {
        btn.onclick = async () => {
          const ci = Number(btn.dataset.copyIdx);
          const cp = copies[ci];
          if (!cp || !cp.path) return;
          await api('/api/games/set-path', {
            method: 'POST',
            body: JSON.stringify({ engineId: g.engineId, gameDir: cp.path, mode: 'remove' })
          }).catch(() => {});
          await loadEngines(false);
        };
      });
      const browseBtn = card.querySelector('.btn-eng-browse');
      if (browseBtn) {
        browseBtn.onclick = async () => {
          try {
            const picked = await api('/api/system/pick-folder', {
              method: 'POST',
              body: JSON.stringify({ title: L(`Выбери папку игры ${g.displayName} (где лежит .exe)`, `Select ${g.displayName} game folder (.exe)`) })
            });
            if (!picked.ok || !picked.path) return;
            const res = await api('/api/games/set-path', {
              method: 'POST',
              body: JSON.stringify({ engineId: g.engineId, gameDir: picked.path, addCopy: Boolean(g.detected) })
            });
            if (res.ok) {
              showToast(t('engines.toast.copyAdded', { name: g.displayName, ver: res.exeVersion || 'OK' }));
              await loadEngines(false);
              await refreshSettingsFromServer().catch(() => {});
            } else {
              showToast(L(
                `В выбранной папке не найден ${res.expected || '.exe'} для ${g.displayName}`,
                `${res.expected || '.exe'} was not found in that folder for ${g.displayName}`
              ));
            }
          } catch (_) {
            showToast(L(`В этой папке не найден главный .exe для ${g.displayName}`, `Main .exe not found in that folder for ${g.displayName}`));
          }
        };
      }
      return card;
    };

    container.innerHTML = '';

    const h1 = document.createElement('div');
    h1.className = 'engines-sec-head';
    h1.innerHTML = `<span>${t('engines.section.flagship')}</span><span class="engines-sec-sub">${t('engines.section.flagshipSub')}</span>`;
    container.appendChild(h1);
    const g1 = document.createElement('div');
    g1.className = 'engine-grid';
    flagships.forEach(g => g1.appendChild(buildCard(g)));
    container.appendChild(g1);

    const h2 = document.createElement('div');
    h2.className = 'engines-sec-head catalog';
    h2.innerHTML = `<span>${t('engines.section.catalog')}</span><span class="engines-sec-sub">${t('engines.section.catalogSub')}</span>`;
    container.appendChild(h2);
    const g2 = document.createElement('div');
    g2.className = 'engine-grid';
    catalog.forEach(g => g2.appendChild(buildCard(g)));
    container.appendChild(g2);

    if (state.highlightEngineId) {
      const target = container.querySelector(`[data-engine-card="${state.highlightEngineId}"]`);
      if (target) target.scrollIntoView({ behavior: 'smooth', block: 'center' });
    }
  }

  async function loadEngines(withToast = false) {
    try {
      const d = await api('/api/engines');
      state.engines = d.engines || [];
      state.enginesMeta = d;
      if (withToast) {
        clearEngineIconCache();
        state.engines.forEach(g => {
          const profCnt = state.profiles.filter(p => p.engineId === g.engineId).length;
          if (g.detected || profCnt > 0) requestEngineIcon(g.engineId, true);
        });
      }
      syncGameRailActive();
      renderEnginesView();
      if (state.gamePickerOpen) renderGamePickerList();
      if (withToast) {
        showToast(t('engines.toast.rescanned', { detected: d.detectedCount || 0, total: d.totalCount || state.engines.length }));
      }
    } catch (_) {}
  }

  // Wire dynamic Game Rail '+' picker, tooltip & filter controls
  const railAddBtn = document.getElementById('railAddGameBtn');
  if (railAddBtn) {
    railAddBtn.onclick = toggleGamePicker;
    railAddBtn.onmouseenter = () => showRailTooltip(railAddBtn, t('rail.addGame'), `<span class="rt-cyan">${escHtml(t('rail.addGameSub'))}</span>`);
    railAddBtn.onmouseleave = hideRailTooltip;
  }
  const railScrollEl = document.getElementById('gameRailList');
  if (railScrollEl) railScrollEl.addEventListener('scroll', hideRailTooltip, { passive: true });
  const gpCloseBtn = document.getElementById('gpCloseBtn');
  if (gpCloseBtn) gpCloseBtn.onclick = closeGamePicker;
  const gpBackdrop = document.getElementById('gamePickerBackdrop');
  if (gpBackdrop) gpBackdrop.onclick = closeGamePicker;
  const gpSearchInput = document.getElementById('gamePickerSearch');
  if (gpSearchInput) {
    gpSearchInput.oninput = () => {
      state.gamePickerSearch = gpSearchInput.value || '';
      renderGamePickerList();
    };
  }
  document.querySelectorAll('#gpFilterBar .gp-filter-chip').forEach(btn => {
    btn.onclick = () => {
      state.gamePickerFilter = btn.dataset.gpFilter || 'all';
      document.querySelectorAll('#gpFilterBar .gp-filter-chip').forEach(b => b.classList.toggle('active', b === btn));
      renderGamePickerList();
    };
  });
  const gpRescanBtn = document.getElementById('gpRescanBtn');
  if (gpRescanBtn) gpRescanBtn.onclick = () => loadEngines(true);
  const gpOpenCatalogBtn = document.getElementById('gpOpenCatalogBtn');
  if (gpOpenCatalogBtn) {
    gpOpenCatalogBtn.onclick = () => {
      closeGamePicker();
      state.highlightEngineId = null;
      switchView('engines');
    };
  }
  document.getElementById('btnRescanEngines').onclick  = () => loadEngines(true);
  document.getElementById('btnOpenCatalogDir').onclick = () => openFolderTarget('engines').catch(() => {});

  // ---- 1-CLICK MO2 & VORTEX ZERO-COPY MIGRATOR (v1.7.2 MIGRATOR PRO) ----
  function makeMo2SafeSlug(profName, idx = 0) {
    const clean = (profName || '').replace(/[^a-zA-Z0-9_-]/g, '_').replace(/_+/g, '_').replace(/^_|_$/g, '').slice(0, 26);
    const tail = (Date.now() + idx).toString().slice(-4);
    return clean ? `mo2_${clean}_${tail}` : `mo2_profile_${tail}`;
  }

  function renderMo2InspectDrawer(info) {
    const box = document.getElementById('migrateDrawer');
    if (!box) return;
    const srcBadge = info.gameDirSource === 'local_bundle'
      ? '<span class="mig-badge local">✓ Встроенная игра (Stock Game)</span>'
      : (info.gameDirSource === 'mo2_ini'
        ? '<span class="mig-badge ini">✓ Из ModOrganizer.ini</span>'
        : '<span class="mig-badge global">↗ Общая установка игры</span>');
    const titleStr = info.packTitle ? `${info.packTitle} (${info.gameName || info.engineId})` : (info.gameName || info.engineId);
    const importAllHtml = info.profiles.length >= 2
      ? `<button class="action-btn cyan small" id="btnImportAllMo2">⚡ Импортировать все (${info.profiles.length})</button>`
      : '';

    box.innerHTML = `
      <div class="mig-head">
        <div>
          <div style="display:flex;align-items:center;gap:8px;flex-wrap:wrap">
            <strong style="color:#e9d5ff">📥 Mod Organizer 2 — ${escHtml(titleStr)}</strong>
            ${srcBadge}
          </div>
          <div style="font-size:11px;color:var(--text-muted);font-family:Consolas,monospace;margin-top:2px">${escHtml(info.mo2Dir)} • ${escHtml(t('migrate.readonlyNote'))}</div>
          ${info.gameDir ? `<div style="font-size:11px;color:#93c5fd;font-family:Consolas,monospace">🎮 ${escHtml(info.gameDir)}</div>` : ''}
        </div>
        <div style="display:flex;align-items:center;gap:6px;flex-shrink:0">
          ${importAllHtml}
          <button class="drawer-close" id="btnCloseMigrateDrawer">✕</button>
        </div>
      </div>
      <div id="migrateProfList" style="display:flex;flex-direction:column;gap:8px;margin-top:8px"></div>
    `;
    const list = box.querySelector('#migrateProfList');

    const doImportSingle = async (pr, idx = 0, switchAfter = true) => {
      const slug = makeMo2SafeSlug(pr.name, idx);
      const r = await api('/api/migrate/import-mo2', {
        method: 'POST',
        body: JSON.stringify({ mo2Dir: info.mo2Dir, mo2ProfileName: pr.name, targetProfileName: slug, copyOverwrite: true })
      });
      if (r.ok && r.profileId && switchAfter) {
        box.classList.add('hidden');
        const extraRb = r.rootBuilderLayers > 0 ? ` • Root Builder: ${r.rootBuilderLayers}` : '';
        showToast(t('migrate.toast.imported', { mods: r.enabledMods, name: r.displayName || pr.name }) + extraRb);
        await loadProfiles();
        state.activeProfileId = r.profileId;
        renderProfileTabs();
        await loadLayers(true);
        switchView('architect');
      }
      return r;
    };

    info.profiles.forEach((pr, idx) => {
      const row = document.createElement('div');
      row.className = 'migrate-prof-row' + (pr.isSelected ? ' selected' : '');
      const selPill = pr.isSelected ? '<span class="mig-badge active-mo2">★ Активный в MO2</span>' : '';
      const rbPill = (pr.rootBuilderMods > 0) ? `<span class="mig-badge rb">Root Builder: ${pr.rootBuilderMods}</span>` : '';
      let diffHtml = '';
      if (info.profiles.length >= 2 && pr.uniqueModCount > 0 && Array.isArray(pr.uniqueMods) && pr.uniqueMods.length) {
        const preview = pr.uniqueMods.slice(0, 5).map(m => escHtml(m)).join(', ');
        const more = pr.uniqueModCount > 5 ? ` + ещё ${pr.uniqueModCount - 5}` : '';
        diffHtml = `<div class="mig-diff-line">✨ Отличия (+${pr.uniqueModCount}): ${preview}${more}</div>`;
      } else if (info.profiles.length >= 2 && pr.uniqueModCount === 0) {
        diffHtml = `<div class="mig-diff-line base">Базовый набор модов сборки</div>`;
      }

      row.innerHTML = `
        <div style="min-width:0;flex:1">
          <div style="display:flex;align-items:center;gap:7px;flex-wrap:wrap">
            <strong style="color:#f8fafc">${escHtml(pr.name)}</strong>
            ${selPill}${rbPill}
          </div>
          <div style="font-size:11px;color:var(--text-dim);margin-top:2px">+${pr.enabledMods} active / -${pr.disabledMods} disabled ${pr.hasPluginsTxt ? '• plugins.txt ✓' : ''} ${pr.hasInis ? '• INI ✓' : ''}</div>
          ${diffHtml}
        </div>
        <button class="action-btn emerald small">${escHtml(t('migrate.btn.importZeroCopy'))}</button>
      `;
      row.querySelector('button').onclick = async (ev) => {
        const btn = ev.currentTarget;
        btn.disabled = true;
        try {
          const r = await doImportSingle(pr, idx, true);
          if (!r.ok) showToast(t('migrate.toast.fail') + (r.error ? ` (${r.error})` : ''));
        } finally {
          btn.disabled = false;
        }
      };
      list.appendChild(row);
    });

    const btnAll = box.querySelector('#btnImportAllMo2');
    if (btnAll) {
      btnAll.onclick = async () => {
        btnAll.disabled = true;
        let lastOkId = '';
        let okCount = 0;
        for (let i = 0; i < info.profiles.length; i++) {
          btnAll.textContent = `Импорт ${i + 1}/${info.profiles.length}...`;
          const r = await doImportSingle(info.profiles[i], i, false);
          if (r.ok && r.profileId) {
            okCount++;
            if (!lastOkId || info.profiles[i].isSelected) lastOkId = r.profileId;
          }
        }
        box.classList.add('hidden');
        if (okCount > 0) {
          showToast(`Импортировано профилей MO2: ${okCount}/${info.profiles.length} (Zero-Copy, 0 лишних ГБ)!`);
          await loadProfiles();
          if (lastOkId) {
            state.activeProfileId = lastOkId;
            renderProfileTabs();
            await loadLayers(true);
            switchView('architect');
          }
        } else {
          showToast(t('migrate.toast.fail'));
        }
      };
    }

    box.querySelector('#btnCloseMigrateDrawer').onclick = () => box.classList.add('hidden');
    box.classList.remove('hidden');
  }

  document.getElementById('btnImportMo2').onclick = async () => {
    try {
      const picked = await api('/api/fork/browse', { method: 'POST' });
      if (!picked.ok || !picked.path) return;
      const info = await api('/api/migrate/inspect-mo2', {
        method: 'POST',
        body: JSON.stringify({ mo2Dir: picked.path })
      });
      if (!info.ok || !info.profiles || !info.profiles.length) {
        showToast(t('migrate.toast.noMo2'));
        return;
      }
      renderMo2InspectDrawer(info);
    } catch (_) {
      showToast(t('migrate.toast.noMo2'));
    }
  };

  document.getElementById('btnImportVortex').onclick = async () => {
    try {
      const picked = await api('/api/fork/browse', { method: 'POST' });
      if (!picked.ok || !picked.path) return;
      const activeProf = state.profiles.find(p => p.id === state.activeProfileId);
      const engId = activeProf ? activeProf.engineId : 'fallout4';
      const r = await api('/api/migrate/import-vortex', {
        method: 'POST',
        body: JSON.stringify({ stagingDir: picked.path, engineId: engId, targetProfileName: `vortex_${engId}_${Date.now().toString().slice(-3)}` })
      });
      if (r.ok && r.profileId) {
        showToast(t('migrate.toast.imported', { mods: r.enabledMods, name: 'Vortex' }));
        await loadProfiles();
        state.activeProfileId = r.profileId;
        renderProfileTabs();
        await loadLayers(true);
        switchView('architect');
      } else {
        showToast(t('migrate.toast.fail'));
      }
    } catch (_) {
      showToast(t('migrate.toast.fail'));
    }
  };

  // ---- MODULE #4: CONFIG OVERLAY DIFF EDITOR + SHARE CODES + FOMOD MEMORY ----
  document.querySelectorAll('#view-configs .cfg-subtab').forEach(btn => {
    btn.onclick = () => {
      state.cfgSubTab = btn.dataset.ctab;
      document.querySelectorAll('#view-configs .cfg-subtab').forEach(b => b.classList.toggle('active', b === btn));
      document.querySelectorAll('#view-configs .cfg-pane').forEach(p => p.classList.toggle('active', p.id === `cpane-${state.cfgSubTab}`));
      if (state.cfgSubTab === 'fomod') loadFomodMemory();
    };
  });

  document.getElementById('cfgSearchInput').addEventListener('input', (e) => {
    state.cfgSearch = e.target.value;
    renderConfigsFileList();
  });
  document.querySelectorAll('[data-cfg-filter]').forEach(btn => {
    btn.onclick = () => {
      state.cfgFilter = btn.dataset.cfgFilter;
      document.querySelectorAll('[data-cfg-filter]').forEach(b => b.classList.toggle('active', b === btn));
      renderConfigsFileList();
    };
  });

  async function loadConfigFiles(refresh = false) {
    try {
      const d = await api(`/api/configs?profileId=${encodeURIComponent(state.activeProfileId)}${refresh ? '&refresh=1' : ''}`);
      state.cfgList = d.configs || [];
      renderConfigsFileList();
    } catch (_) {}
  }

  function renderConfigsFileList() {
    const el = document.getElementById('cfgFileList');
    if (!el) return;
    const q = state.cfgSearch.trim().toLowerCase();
    const list = state.cfgList.filter(c => {
      if (q && !c.relPath.toLowerCase().includes(q) && !(c.ownerMod || '').toLowerCase().includes(q)) return false;
      if (state.cfgFilter === 'patched' && !(c.patchCount > 0)) return false;
      if (['ini', 'toml', 'json'].includes(state.cfgFilter) && c.format !== state.cfgFilter) return false;
      return true;
    });
    if (!list.length) {
      el.innerHTML = `<div class="loading-state">${t('cfg.empty')}</div>`;
      return;
    }
    el.innerHTML = '';
    const frag = document.createDocumentFragment();
    list.slice(0, 200).forEach(c => {
      const item = document.createElement('button');
      item.className = 'cfg-file-item'
        + (c.patchCount > 0 ? ' patched' : '')
        + (state.cfgActiveFile === c.relPath ? ' active' : '');
      const diffBadge = c.patchCount > 0 ? `<span class="cfg-fmt-badge diff">${c.patchCount} DIFF</span>` : '';
      item.innerHTML = `
        <div class="cfg-file-top">
          <span class="cfg-file-name" title="${c.relPath}">${c.relPath}</span>
          <span style="display:flex;gap:3px;flex-shrink:0">${diffBadge}<span class="cfg-fmt-badge ${c.format}">${c.format}</span></span>
        </div>
        <span class="cfg-file-owner" title="${c.ownerMod}">${c.ownerMod}</span>
      `;
      item.onclick = () => openConfigFile(c.relPath);
      frag.appendChild(item);
    });
    el.appendChild(frag);
  }

  async function openConfigFile(relPath) {
    state.cfgActiveFile = relPath;
    state.cfgRawMode = false;
    renderConfigsFileList();
    const d = await api(`/api/configs/read?profileId=${encodeURIComponent(state.activeProfileId)}&relPath=${encodeURIComponent(relPath)}`);
    state.cfgActiveData = d;
    renderConfigEditor();
  }

  function renderConfigEditor() {
    const d = state.cfgActiveData;
    const box = document.getElementById('cfgEntriesBox');
    const rawPre = document.getElementById('cfgRawPreview');
    if (!d) return;

    document.getElementById('cfgActiveFile').textContent = d.relPath;
    document.getElementById('cfgActiveOwner').textContent = `${d.ownerMod} • ${d.format.toUpperCase()} • ${d.hasOverlay ? t('cfg.status.patched', { n: d.patchCount }) : t('cfg.status.pristine')}`;
    document.getElementById('btnCfgRawToggle').classList.remove('hidden');
    document.getElementById('btnCfgSave').classList.remove('hidden');
    document.getElementById('btnCfgRevert').classList.toggle('hidden', !d.hasOverlay);

    rawPre.textContent = d.rawPreview || '';
    rawPre.classList.toggle('hidden', !state.cfgRawMode);
    box.classList.toggle('hidden', state.cfgRawMode);
    if (state.cfgRawMode) return;

    const entries = d.entries || [];
    if (!entries.length) {
      box.innerHTML = `<div class="loading-state">${t('cfg.noKeys')}</div>`;
      return;
    }

    const frag = document.createDocumentFragment();
    let lastSec = null;
    entries.forEach((ent, idx) => {
      if (ent.section && ent.section !== lastSec) {
        const sh = document.createElement('div');
        sh.className = 'cfg-sec-banner';
        sh.textContent = `[${ent.section}]`;
        frag.appendChild(sh);
        lastSec = ent.section;
      }
      const row = document.createElement('div');
      row.className = 'cfg-kv-row' + (ent.modified ? ' modified' : '');
      const baseNote = ent.modified ? `<div class="cfg-kv-base">Base: ${ent.baseValue}</div>` : '';
      let ctrlHtml = '';
      if (ent.valueType === 'bool') {
        const isOn = String(ent.value).toLowerCase() === 'true';
        ctrlHtml = `<button class="cfg-bool-btn ${isOn ? 'on' : ''}" data-eidx="${idx}">${isOn ? 'true' : 'false'}</button>`;
      } else {
        const esc = String(ent.value ?? '').replace(/"/g, '&quot;');
        ctrlHtml = `<input type="text" class="cfg-kv-input" data-eidx="${idx}" value="${esc}" />`;
      }
      row.innerHTML = `
        <div><div class="cfg-kv-key">${ent.key}</div>${baseNote}</div>
        <div>${ctrlHtml}</div>
        <span class="cfg-fmt-badge ${ent.modified ? 'diff' : ''}">${ent.modified ? 'DIFF' : ent.valueType}</span>
      `;
      const boolBtn = row.querySelector('.cfg-bool-btn');
      if (boolBtn) {
        boolBtn.onclick = () => {
          const next = String(ent.value).toLowerCase() === 'true' ? 'false' : 'true';
          ent.value = next;
          ent.modified = (ent.value !== ent.baseValue);
          renderConfigEditor();
        };
      }
      const inp = row.querySelector('.cfg-kv-input');
      if (inp) {
        inp.addEventListener('input', () => {
          ent.value = inp.value;
          ent.modified = (ent.value !== ent.baseValue);
          row.classList.toggle('modified', ent.modified);
        });
      }
      frag.appendChild(row);
    });
    box.innerHTML = '';
    box.appendChild(frag);
  }

  document.getElementById('btnCfgRawToggle').onclick = () => {
    state.cfgRawMode = !state.cfgRawMode;
    renderConfigEditor();
  };

  document.getElementById('btnCfgSave').onclick = async () => {
    const d = state.cfgActiveData;
    if (!d) return;
    const patches = (d.entries || [])
      .filter(e => e.value !== e.baseValue)
      .map(e => ({ section: e.section, key: e.key, value: String(e.value), baseValue: String(e.baseValue) }));
    const r = await api('/api/configs/save', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId, relPath: d.relPath, patches })
    });
    if (r.ok) {
      showToast(t('cfg.toast.saved', { count: r.patchCount }));
      await loadConfigFiles(false);
      await openConfigFile(d.relPath);
    }
  };

  document.getElementById('btnCfgRevert').onclick = async () => {
    const d = state.cfgActiveData;
    if (!d) return;
    const r = await api('/api/configs/revert', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId, relPath: d.relPath })
    });
    if (r.ok) {
      showToast(t('cfg.toast.reverted'));
      await loadConfigFiles(false);
      await openConfigFile(d.relPath);
    }
  };

  document.getElementById('btnReapplyAllPatches').onclick = async () => {
    const r = await api('/api/configs/reapply-all', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId })
    });
    if (r.ok) {
      showToast(t('cfg.toast.reapplied', { files: r.reappliedFiles, keys: r.totalPatchedKeys }));
      await loadConfigFiles(false);
      if (state.cfgActiveFile) await openConfigFile(state.cfgActiveFile);
    }
  };

  // ---- SHAREABLE PROFILE CODES ----
  let lastExportCode = '';
  document.getElementById('btnShareExport').onclick = async () => {
    const r = await api('/api/share/export', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId })
    });
    if (r.ok) {
      lastExportCode = r.code;
      const out = document.getElementById('shareExportOutput');
      out.value = r.code;
      out.classList.remove('hidden');
      document.getElementById('btnShareCopy').classList.remove('hidden');
      const badges = document.getElementById('shareExportBadges');
      badges.innerHTML = `
        <span class="crash-pill ok">${r.displayCode}</span>
        <span class="crash-pill">${r.modCount} mods</span>
        <span class="crash-pill">${r.patchCount} config diffs</span>
        <span class="crash-pill">${r.fomodCount} FOMOD</span>
        <span class="crash-pill">${r.rawBytes} B → ${r.encodedChars} chars</span>
      `;
      badges.classList.remove('hidden');
      showToast(t('share.toast.exported', { id: r.displayCode }));
    }
  };

  document.getElementById('btnShareCopy').onclick = () => {
    if (!lastExportCode) return;
    copyTextToClipboard(lastExportCode).then(() => showToast(t('share.toast.copied')));
  };

  document.getElementById('btnShareInspect').onclick = async () => {
    const code = (document.getElementById('shareImportInput').value || '').trim();
    const box = document.getElementById('shareInspectResult');
    if (!code) return;
    try {
      const r = await api('/api/share/inspect', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, code })
      });
      box.innerHTML = `
        <div><strong style="color:#6ee7b7">✓ ${r.displayCode}</strong> • ${r.sourceProfile} (${r.engineId})</div>
        <div>${t('share.preview.stats', { matched: r.matchedMods, total: r.totalMods, missing: r.missingMods, patches: r.configPatchCount, fomod: r.fomodCount })}</div>
        ${(r.missingList && r.missingList.length) ? `<div style="font-size:11px;color:#fbbf24">Missing: ${r.missingList.slice(0, 6).join(', ')}</div>` : ''}
      `;
      box.classList.remove('hidden');
      document.getElementById('btnShareApply').classList.remove('hidden');
    } catch (_) {
      box.innerHTML = `<div style="color:#fda4af">${t('share.toast.invalid')}</div>`;
      box.classList.remove('hidden');
      document.getElementById('btnShareApply').classList.add('hidden');
    }
  };

  document.getElementById('btnShareApply').onclick = async () => {
    const code = (document.getElementById('shareImportInput').value || '').trim();
    if (!code) return;
    const r = await api('/api/share/apply', {
      method: 'POST',
      body: JSON.stringify({ profileId: state.activeProfileId, code })
    });
    if (r.ok) {
      showToast(t('share.toast.applied', { snap: r.snapshotId, matched: r.matchedApplied, patches: r.patchesApplied }));
      await loadLayers(true);
      await loadConfigFiles(true);
      await loadFomodMemory();
    }
  };

  // ---- FOMOD SELECTION MEMORY ----
  async function loadFomodMemory() {
    try {
      const d = await api(`/api/fomod/memory?profileId=${encodeURIComponent(state.activeProfileId)}`);
      state.fomodRecords = d.records || [];
      renderFomodMemory();
    } catch (_) {}
  }

  function renderFomodMemory() {
    const el = document.getElementById('fomodMemoryList');
    if (!el) return;
    if (!state.fomodRecords.length) {
      el.innerHTML = `<div class="loading-state">${t('fomod.empty')}</div>`;
      return;
    }
    el.innerHTML = '';
    state.fomodRecords.forEach(rec => {
      const card = document.createElement('div');
      card.className = 'fomod-card';
      const chips = [];
      Object.entries(rec.selections || {}).forEach(([gk, opts]) => {
        (opts || []).forEach(o => chips.push(`<span class="fomod-chip">${o}</span>`));
      });
      card.innerHTML = `
        <div style="min-width:0;flex:1">
          <div style="display:flex;align-items:center;gap:8px;flex-wrap:wrap">
            <strong style="color:#ecfeff">${rec.modName || rec.modKey}</strong>
            <span class="crash-pill">v${rec.modVersion || '1.0'}</span>
            <span style="font-size:11px;color:var(--text-muted)">${rec.savedAt || ''}</span>
          </div>
          <div class="fomod-chips">${chips.join('')}</div>
        </div>
        <div style="display:flex;gap:6px;flex-shrink:0">
          <button class="action-btn emerald small btn-fomod-replay">${t('fomod.btn.replay')}</button>
          <button class="action-btn ghost small btn-fomod-del">✕</button>
        </div>
      `;
      card.querySelector('.btn-fomod-replay').onclick = async () => {
        const picked = await api('/api/fork/browse', { method: 'POST' });
        if (!picked.ok || !picked.path) return;
        const r = await api('/api/fomod/replay', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, modKey: rec.modKey, sourceDir: picked.path, mountAsFork: true })
        });
        if (r.ok) {
          showToast(t('fomod.toast.replayed', { files: r.copiedFiles, matched: r.matchedChoices }));
          await loadLayers(true);
        }
      };
      card.querySelector('.btn-fomod-del').onclick = async () => {
        await api('/api/fomod/delete', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, modKey: rec.modKey })
        });
        await loadFomodMemory();
      };
      el.appendChild(card);
    });
  }

  document.getElementById('btnFomodBrowse').onclick = async () => {
    try {
      const picked = await api('/api/fork/browse', { method: 'POST' });
      if (!picked.ok || !picked.path) return;
      const d = await api('/api/fomod/parse', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, fomodDir: picked.path })
      });
      if (!d.ok) { showToast(t('fomod.toast.noXml')); return; }
      const wiz = document.getElementById('fomodWizardBox');
      let html = `<div style="display:flex;justify-content:space-between;align-items:center">
        <strong>${d.moduleName || d.modKey} ${d.hasMemory ? '• ★ ' + t('fomod.rememberedTag') : ''}</strong>
        <div style="display:flex;gap:6px">
          <button class="action-btn cyan small" id="btnFomodSaveWiz">${t('fomod.btn.saveMemory')}</button>
          <button class="action-btn emerald small" id="btnFomodInstallWiz">${t('fomod.btn.installFork')}</button>
          <button class="drawer-close" id="btnFomodCloseWiz">✕</button>
        </div>
      </div>`;
      (d.steps || []).forEach(st => {
        (st.groups || []).forEach(g => {
          const gk = `${st.name}::${g.name}`;
          html += `<div style="font-size:11px;color:var(--cyan-bright);margin-top:4px">${st.name} / ${g.name} (${g.type})</div>`;
          (g.plugins || []).forEach(p => {
            html += `<label style="display:flex;align-items:center;gap:6px;font-size:12px;color:#e2e8f0">
              <input type="checkbox" class="fomod-opt-chk" data-gk="${gk.replace(/"/g, '&quot;')}" value="${p.name.replace(/"/g, '&quot;')}" ${p.remembered ? 'checked' : ''} />
              <span>${p.name}</span>
            </label>`;
          });
        });
      });
      wiz.innerHTML = html;
      wiz.classList.remove('hidden');

      const collectSel = () => {
        const sel = {};
        wiz.querySelectorAll('.fomod-opt-chk:checked').forEach(c => {
          const k = c.dataset.gk;
          if (!sel[k]) sel[k] = [];
          sel[k].push(c.value);
        });
        return sel;
      };
      document.getElementById('btnFomodCloseWiz').onclick = () => wiz.classList.add('hidden');
      document.getElementById('btnFomodSaveWiz').onclick = async () => {
        await api('/api/fomod/save', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, modKey: d.modKey, modName: d.moduleName || d.modKey, modVersion: '1.0', selections: collectSel() })
        });
        showToast(t('fomod.toast.saved', { name: d.moduleName || d.modKey }));
        await loadFomodMemory();
      };
      document.getElementById('btnFomodInstallWiz').onclick = async () => {
        await api('/api/fomod/save', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, modKey: d.modKey, modName: d.moduleName || d.modKey, modVersion: '1.0', selections: collectSel() })
        });
        const r = await api('/api/fomod/replay', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, modKey: d.modKey, sourceDir: picked.path, mountAsFork: true })
        });
        if (r.ok) {
          showToast(t('fomod.toast.replayed', { files: r.copiedFiles, matched: r.matchedChoices }));
          wiz.classList.add('hidden');
          await loadFomodMemory();
          await loadLayers(true);
        }
      };
    } catch (_) {
      showToast(t('fomod.toast.noXml'));
    }
  };

  // ---- NEXUS MODS COLLECTIONS & NXM:// AUTO-DOWNLOADER ----
  let nexusPollTimer = null;
  let lastInstalledNexusProfId = '';

  function renderRateLimitPill(rl) {
    const el = document.getElementById('nexusRlPill');
    if (!el) return;
    if (rl && rl.known) {
      el.textContent = `API: ${rl.dailyRemaining}/${rl.dailyLimit} d • ${rl.hourlyRemaining}/${rl.hourlyLimit} h`;
      el.classList.remove('hidden');
    }
  }

  async function loadNexusAccount(verify = false) {
    try {
      const d = await api(`/api/nexus/account${verify ? '?verify=1' : ''}`);
      const pill = document.getElementById('nexusAccPill');
      const line = document.getElementById('nexusUserLine');
      const disBtn = document.getElementById('btnNexusDisconnect');
      renderRateLimitPill(d.rateLimits);
      const nxmChk = document.getElementById('chkNxmHandler');
      if (nxmChk) nxmChk.checked = Boolean(d.nxmRegistered);
      const prevEl = document.getElementById('nxmPrevHint');
      if (prevEl) prevEl.textContent = d.nxmPrevious ? t('nexus.nxm.backupSaved') : '';

      const keyInp = document.getElementById('nexusApiKeyInput');
      const isOAuth = d.authMode === 'oauth';
      state.nexusConnected = Boolean(d.hasKey);
      state.nexusAuthMode  = d.authMode || 'none';
      state.nexusUsername  = d.name || '';
      if (typeof updateSidebarLiveSummary === 'function') updateSidebarLiveSummary();
      if (d.hasKey) {
        pill.classList.add('connected');
        const modeTag = isOAuth ? ' • OAuth2' : '';
        pill.textContent = d.name
          ? `✓ ${d.name}${d.isPremium ? ' • Premium' : ''}${modeTag}`
          : `✓ ${d.maskedKey}`;
        disBtn.classList.remove('hidden');
        if (d.name) {
          const tierStr = `${d.isPremium ? 'Premium ✓' : 'Free'}${isOAuth ? ' • OAuth 2.0 PKCE' : ''}`;
          line.textContent = t('nexus.userConnected', { name: d.name, tier: tierStr });
        } else {
          line.textContent = isOAuth
            ? `✓ ${t('nexus.oauth.saved', { mask: d.maskedKey })}`
            : `✓ API-ключ сохранён (${d.maskedKey}) — повторно вводить не нужно`;
        }
        line.classList.remove('hidden');
        if (keyInp) keyInp.placeholder = `✓ ${d.maskedKey}`;
      } else {
        pill.classList.remove('connected');
        pill.textContent = t('nexus.status.disconnected');
        disBtn.classList.add('hidden');
        line.classList.add('hidden');
        if (keyInp) keyInp.placeholder = t('nexus.keyPlaceholder');
      }
      // Auto-resume live Nexus collection progress bar after UI reload (F5) without interrupting C++ download!
      const job = await api('/api/nexus/job').catch(() => null);
      if (job && (job.running || (job.state && job.state !== 'IDLE' && job.totalMods > 0))) {
        pollNexusJob();
        if (job.running && !nexusPollTimer) nexusPollTimer = setInterval(pollNexusJob, 600);
      }
    } catch (_) {}
  }

  const chkNxm = document.getElementById('chkNxmHandler');
  if (chkNxm) {
    chkNxm.onchange = async () => {
      try {
        const r = await api('/api/nexus/nxm-handler', {
          method: 'POST',
          body: JSON.stringify({ enabled: chkNxm.checked })
        });
        if (r.ok) {
          showToast(t(r.registeredToStratum ? 'nexus.nxm.toastOn' : 'nexus.nxm.toastOff'));
          await loadNexusAccount(false);
        }
      } catch (_) {}
    };
  }

  const btnNxmGo = document.getElementById('btnNexusNxmGo');
  if (btnNxmGo) {
    btnNxmGo.onclick = async () => {
      const nxmUrl = (document.getElementById('nexusNxmInput').value || '').trim();
      if (!nxmUrl) return;
      try {
        const r = await api('/api/nexus/nxm', {
          method: 'POST',
          body: JSON.stringify({ nxmUrl, profileId: state.activeProfileId })
        });
        renderRateLimitPill(r.rateLimits);
        if (r.ok) {
          document.getElementById('nexusNxmInput').value = '';
          showToast(t('nexus.nxm.toastInstalled', { name: r.modName }));
          await loadLayers(true);
        }
      } catch (_) {
        showToast(t('nexus.nxm.toastFail'));
      }
    };
  }

  const btnChkUpd = document.getElementById('btnNexusCheckUpdates');
  if (btnChkUpd) {
    btnChkUpd.onclick = async () => {
      try {
        const r = await api('/api/nexus/check-updates', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId })
        });
        renderRateLimitPill(r.rateLimits);
        const card = document.getElementById('nexusUpdatesCard');
        const list = document.getElementById('nexusUpdatesList');
        if (!r.mods || !r.mods.length) {
          list.innerHTML = `<div style="padding:6px;color:#94a3b8">${t('nexus.updates.none')}</div>`;
        } else {
          list.innerHTML = r.mods.map(m =>
            `<div>${m.updateAvailable ? '🟡' : '🟢'} <strong>${m.modName}</strong> — v${m.installedVersion} → v${m.latestVersion} ${m.fromCache ? '(cache)' : ''}</div>`
          ).join('');
        }
        card.classList.remove('hidden');
      } catch (_) {
        showToast(t('nexus.toast.connectFirst'));
      }
    };
  }
  const btnClsUpd = document.getElementById('btnCloseNexusUpdates');
  if (btnClsUpd) btnClsUpd.onclick = () => document.getElementById('nexusUpdatesCard').classList.add('hidden');

  const btnGetKey = document.getElementById('btnNexusGetKey');
  if (btnGetKey) btnGetKey.onclick = () => openFolderTarget('nexus_keys').catch(() => {});

  let nexusOAuthTimer = null;
  function stopNexusOAuthPoll() {
    if (nexusOAuthTimer) { clearInterval(nexusOAuthTimer); nexusOAuthTimer = null; }
    const btnStart = document.getElementById('btnNexusOAuth');
    const btnCancel = document.getElementById('btnNexusOAuthCancel');
    if (btnStart) btnStart.disabled = false;
    if (btnCancel) btnCancel.classList.add('hidden');
  }

  const btnNexOAuth = document.getElementById('btnNexusOAuth');
  const btnNexOAuthCancel = document.getElementById('btnNexusOAuthCancel');
  if (btnNexOAuth) {
    btnNexOAuth.onclick = async () => {
      const statusEl = document.getElementById('nexusOAuthStatus');
      try {
        btnNexOAuth.disabled = true;
        if (btnNexOAuthCancel) btnNexOAuthCancel.classList.remove('hidden');
        if (statusEl) {
          statusEl.textContent = t('nexus.oauth.waiting');
          statusEl.classList.remove('hidden');
        }
        const r = await api('/api/nexus/oauth/start', { method: 'POST', body: '{}' });
        if (!r.ok) {
          stopNexusOAuthPoll();
          if (statusEl) statusEl.textContent = t('nexus.oauth.error', { err: r.error || 'start_failed' });
          showToast(t('nexus.oauth.error', { err: r.error || 'start_failed' }));
          return;
        }
        if (nexusOAuthTimer) clearInterval(nexusOAuthTimer);
        nexusOAuthTimer = setInterval(async () => {
          try {
            const st = await api('/api/nexus/oauth/status');
            if (st.state === 'DONE') {
              stopNexusOAuthPoll();
              if (statusEl) statusEl.classList.add('hidden');
              await loadNexusAccount(false);
              showToast(t('nexus.oauth.connected', { name: st.username || 'Nexus' }));
            } else if (st.state === 'ERROR') {
              stopNexusOAuthPoll();
              if (statusEl) {
                statusEl.textContent = t('nexus.oauth.error', { err: st.error || 'oauth_failed' });
                statusEl.classList.remove('hidden');
              }
              showToast(t('nexus.oauth.error', { err: st.error || 'oauth_failed' }));
            } else if (st.state === 'CANCELLED') {
              stopNexusOAuthPoll();
              if (statusEl) statusEl.classList.add('hidden');
            }
          } catch (_) {}
        }, 1000);
      } catch (_) {
        stopNexusOAuthPoll();
        showToast(t('nexus.oauth.error', { err: 'network' }));
      }
    };
  }
  if (btnNexOAuthCancel) {
    btnNexOAuthCancel.onclick = async () => {
      await api('/api/nexus/oauth/cancel', { method: 'POST' }).catch(() => {});
      stopNexusOAuthPoll();
      const statusEl = document.getElementById('nexusOAuthStatus');
      if (statusEl) statusEl.classList.add('hidden');
    };
  }

  const btnNexConn = document.getElementById('btnNexusConnect');
  if (btnNexConn) {
    btnNexConn.onclick = async () => {
      const apiKey = (document.getElementById('nexusApiKeyInput').value || '').trim();
      if (!apiKey) { showToast(t('nexus.toast.enterKey')); return; }
      try {
        const r = await api('/api/nexus/connect', { method: 'POST', body: JSON.stringify({ apiKey }) });
        if (r.ok) {
          document.getElementById('nexusApiKeyInput').value = '';
          const pill = document.getElementById('nexusAccPill');
          const line = document.getElementById('nexusUserLine');
          pill.classList.add('connected');
          pill.textContent = `✓ ${r.name}${r.isPremium ? ' • Premium' : ''}`;
          line.textContent = t('nexus.userConnected', { name: r.name, tier: r.isPremium ? 'Premium ✓' : 'Free' });
          line.classList.remove('hidden');
          document.getElementById('btnNexusDisconnect').classList.remove('hidden');
          showToast(t('nexus.toast.connected', { name: r.name }));
        } else {
          showToast(t('nexus.toast.badKey'));
        }
      } catch (_) {
        showToast(t('nexus.toast.badKey'));
      }
    };
  }

  const btnNexDis = document.getElementById('btnNexusDisconnect');
  if (btnNexDis) {
    btnNexDis.onclick = async () => {
      await api('/api/nexus/disconnect', { method: 'POST' }).catch(() => {});
      await loadNexusAccount(false);
      showToast(t('nexus.toast.disconnected'));
    };
  }

  const btnNexPrev = document.getElementById('btnNexusPreview');
  if (btnNexPrev) {
    btnNexPrev.onclick = async () => {
      const url = (document.getElementById('nexusUrlInput').value || '').trim();
      if (!url) { showToast(t('nexus.toast.enterUrl')); return; }
      try {
        const r = await api('/api/nexus/collection/preview', { method: 'POST', body: JSON.stringify({ url }) });
        if (!r.ok) { showToast(t('nexus.toast.notFound')); return; }
        document.getElementById('nexusPrevName').textContent = r.name || r.slug;
        document.getElementById('nexusPrevGame').textContent = (r.engineId || r.domainName || '').toUpperCase();
        document.getElementById('nexusPrevMeta').textContent = t('nexus.previewMeta', {
          author: r.author || 'Nexus',
          req: r.requiredCount || 0,
          opt: r.optionalCount || 0,
          size: formatBytes(r.totalSizeBytes || 0)
        });
        const ml = document.getElementById('nexusModPreviewList');
        const extSummaryParts = [];
        if (r.bundleCount > 0) extSummaryParts.push(L(`📦 Встроено (bundle): ${r.bundleCount} — ставится автопилотом`, `📦 Bundled: ${r.bundleCount} — installed automatically`));
        if (r.directCount > 0) extSummaryParts.push(L(`⬇ Прямые ссылки: ${r.directCount} — можно скачать из STRATUM`, `⬇ Direct links: ${r.directCount} — 1-click download in STRATUM`));
        if (r.browseCount > 0) extSummaryParts.push(L(`🔗 Внешние сайты (LoversLab/Discord и др.): ${r.browseCount} — список появится на Главной профиля`, `🔗 External sites: ${r.browseCount} — shown on profile Home`));
        const extBannerHtml = extSummaryParts.length
          ? `<div class="nex-ext-note">🧩 <strong>${L('Не-Nexus ресурсы:', 'Non-Nexus sources:')}</strong> ${extSummaryParts.join(' • ')}</div>`
          : '';
        ml.innerHTML = extBannerHtml + (r.mods || []).slice(0, 60).map((m, i) =>
          `<div>${i + 1}. ${escHtml(m.modName)} ${m.optional ? `<span style="color:#94a3b8">(${L('опц.', 'opt.')})</span>` : ''}</div>`
        ).join('') + ((r.mods || []).length > 60 ? `<div style="color:#67e8f9">+ ${L('ещё', 'more')} ${r.mods.length - 60}...</div>` : '');
        document.getElementById('nexusPreviewBox').classList.remove('hidden');
      } catch (_) {
        showToast(t('nexus.toast.notFound'));
      }
    };
  }

  async function pollNexusJob() {
    try {
      const j = await api('/api/nexus/job');
      const card = document.getElementById('nexusProgressCard');
      card.classList.remove('hidden');
      const pct = j.totalMods > 0 ? Math.min(100, Math.round((j.installedMods / j.totalMods) * 100)) : (j.state === 'DONE' ? 100 : 10);
      document.getElementById('nexusBarFill').style.width = `${pct}%`;
      const speed = (Number(j.speedMBs || 0) / 10).toFixed(1);
      const meta = document.getElementById('nexusProgMeta');
      if (j.state === 'DONE') {
        meta.textContent = t('nexus.prog.done', { count: j.installedMods, size: formatBytes(j.totalDownloadedBytes || 0) });
        document.getElementById('btnNexusCancel').classList.add('hidden');
        document.getElementById('nexusDoneRow').classList.remove('hidden');
        lastInstalledNexusProfId = j.profileId || '';
        clearInterval(nexusPollTimer);
        nexusPollTimer = null;
        await loadProfiles();
        // Auto-select the newly installed collection profile so hitting LAUNCH runs the collection (never an old empty profile!)
        if (lastInstalledNexusProfId) {
          const existsInList = (state.allProfiles || state.profiles || []).some(p => p.id === lastInstalledNexusProfId);
          if (existsInList) {
            state.activeProfileId = lastInstalledNexusProfId;
            saveLastProfile(lastInstalledNexusProfId);
            renderProfileTabs();
            syncGameRailActive();
            await loadLayers(true);
          }
        }
      } else if (j.state === 'AUTH_REQUIRED' || j.state === 'PREMIUM_REQUIRED' || j.state === 'RATE_LIMITED' || j.state === 'ERROR' || j.state === 'CANCELLED') {
        renderRateLimitPill(j.rateLimits);
        if (j.state === 'AUTH_REQUIRED') meta.textContent = t('nexus.err.auth');
        else if (j.state === 'PREMIUM_REQUIRED' || j.message === 'nexus_premium_required') meta.textContent = t('nexus.err.premium');
        else if (j.state === 'RATE_LIMITED') meta.textContent = t('nexus.err.rateLimit');
        else meta.textContent = `${j.state}: ${j.message || ''}`;
        document.getElementById('btnNexusCancel').classList.add('hidden');
        clearInterval(nexusPollTimer);
        nexusPollTimer = null;
      } else {
        renderRateLimitPill(j.rateLimits);
        meta.textContent = `[${j.currentIndex || 0}/${j.totalMods || '?'}] ${j.currentModName || j.message} • ${speed} MB/s`;
        document.getElementById('btnNexusCancel').classList.remove('hidden');
        document.getElementById('nexusDoneRow').classList.add('hidden');
      }
      const errEl = document.getElementById('nexusProgErrors');
      if (j.errors && j.errors.length) {
        errEl.textContent = j.errors.slice(0, 5).join(' | ');
        errEl.classList.remove('hidden');
      } else {
        errEl.classList.add('hidden');
      }
    } catch (_) {}
  }

  const btnNexInst = document.getElementById('btnNexusInstall');
  if (btnNexInst) {
    btnNexInst.onclick = async () => {
      const url = (document.getElementById('nexusUrlInput').value || '').trim();
      if (!url) return;
      const includeOptional  = document.getElementById('nexusOptChk').checked;
      const createNewProfile = document.getElementById('nexusNewProfChk').checked;
      try {
        const r = await api('/api/nexus/collection/install', {
          method: 'POST',
          body: JSON.stringify({ url, profileId: state.activeProfileId, includeOptional, createNewProfile })
        });
        if (r.ok) {
          document.getElementById('nexusProgressCard').classList.remove('hidden');
          document.getElementById('nexusDoneRow').classList.add('hidden');
          if (nexusPollTimer) clearInterval(nexusPollTimer);
          pollNexusJob();
          nexusPollTimer = setInterval(pollNexusJob, 600);
        }
      } catch (e) {
        const em = String((e && e.message) || '');
        if (em.includes('409')) {
          showToast(L('Сейчас уже идёт загрузка другой коллекции — смотри прогресс ниже (или нажми «Отмена»).', 'Another collection is already downloading — see live progress below (or click Cancel).'));
          const card = document.getElementById('nexusProgressCard');
          if (card) {
            card.classList.remove('hidden');
            card.scrollIntoView({ behavior: 'smooth', block: 'nearest' });
          }
          pollNexusJob();
          if (!nexusPollTimer) nexusPollTimer = setInterval(pollNexusJob, 600);
        } else if (em.includes('400')) {
          showToast(t('nexus.toast.notFound'));
        } else {
          showToast(t('nexus.toast.connectFirst'));
        }
      }
    };
  }

  const btnNexCancel = document.getElementById('btnNexusCancel');
  if (btnNexCancel) btnNexCancel.onclick = () => api('/api/nexus/job/cancel', { method: 'POST' }).catch(() => {});

  const btnNexOpen = document.getElementById('btnNexusOpenInstalled');
  if (btnNexOpen) {
    btnNexOpen.onclick = async () => {
      if (lastInstalledNexusProfId) {
        state.activeProfileId = lastInstalledNexusProfId;
        saveLastProfile(lastInstalledNexusProfId);
        renderProfileTabs();
        await loadLayers(true);
      }
      switchView('player');
    };
  }

  // ---- NATIVE WABBAJACK (.wabbajack) MODLIST IMPORTER ----
  let wjPollTimer = null;
  let lastInstalledWjProfId = '';
  let lastWjInspect = null;
  let lastWjManualItems = [];
  let lastWjDestDir = '';

  function normWjUrl(u) {
    const s = String(u || '').trim().replace(/#.*$/, '').replace(/\/+$/, '');
    const m = s.match(/^(https?:\/\/[^/?#]+)(.*)$/i);
    return m ? (m[1].toLowerCase() + m[2]) : s.toLowerCase();
  }

  function getWjBrowserItems(items) {
    const arr = Array.isArray(items) ? items : [];
    // Exclude closed Wabbajack CDN items (not downloadable in a web browser; BYOF local folder reuse only)
    const valid = arr.filter(x => x && x.sourceType !== 'wabbajack_cdn' && typeof x.url === 'string' && x.url.startsWith('https://'));
    // Group contiguously by normalized URL; pending groups first, fully-downloaded groups after
    const groups = [];
    const byUrl = new Map();
    for (const it of valid) {
      const k = normWjUrl(it.url);
      let g = byUrl.get(k);
      if (!g) {
        g = { key: k, items: [], hasPending: false };
        byUrl.set(k, g);
        groups.push(g);
      }
      if (!it.downloaded) g.hasPending = true;
      g.items.push(it);
    }
    groups.sort((a, b) => (a.hasPending === b.hasPending) ? 0 : (a.hasPending ? -1 : 1));
    const out = [];
    for (const g of groups) {
      g.items.sort((a, b) => (!!a.downloaded === !!b.downloaded) ? 0 : (a.downloaded ? 1 : -1));
      for (const it of g.items) out.push(it);
    }
    return out;
  }

  let wjBrowserWatchTimer = null;

  function startWjBrowserWatcher(totalBrowserItems) {
    if (wjBrowserWatchTimer) clearInterval(wjBrowserWatchTimer);
    let lastDoneCnt = -1;
    wjBrowserWatchTimer = setInterval(async () => {
      try {
        const st = await api('/api/browser/status');
        if (!st) return;
        const tot = st.totalItems || totalBrowserItems || 0;
        const done = st.downloadedCount || 0;
        const rem = Math.max(0, tot - done);
        if (done !== lastDoneCnt) {
          lastDoneCnt = done;
          const baseLbl = (typeof i18n !== 'undefined' && i18n.t) ? i18n.t('wj.btnBrowser') : '🌐 Браузер для ручных';
          const btnPrevBr = document.getElementById('btnWjOpenBrowserPrev');
          if (btnPrevBr && !btnPrevBr.classList.contains('hidden')) {
            btnPrevBr.textContent = `${baseLbl} (${done}/${tot}${rem === 0 && tot > 0 ? ' ✓' : ''})`;
          }
          const progBrBtn = document.getElementById('btnWjProgBrowser');
          if (progBrBtn && !progBrBtn.classList.contains('hidden')) {
            if (rem > 0) progBrBtn.textContent = `${baseLbl} (${done}/${tot})`;
            else progBrBtn.classList.add('hidden');
          }
        }
        if (!st.open) {
          clearInterval(wjBrowserWatchTimer);
          wjBrowserWatchTimer = null;
          if ((document.getElementById('wjPathInput')?.value || '').trim()) {
            inspectWabbajackFromInputs();
          }
        }
      } catch (_) {}
    }, 1200);
  }

  async function openWabbajackDownloadBrowser(items, destDir, startIndex = 0) {
    const valid = getWjBrowserItems(items);
    if (!valid.length) {
      showToast('Нет ручных файлов с внешними HTTPS-ссылками.');
      return false;
    }
    const targetDir = (destDir || lastWjDestDir || (document.getElementById('wjDownloadsInput')?.value || '').trim());
    if (!targetDir) {
      showToast('Сначала разберите .wabbajack файл, чтобы определить папку загрузок.');
      return false;
    }
    const payload = {
      profileId: lastInstalledWjProfId || 'wabbajack',
      destDir: targetDir,
      language: (typeof i18n !== 'undefined' && i18n.currentCode) ? i18n.currentCode : 'en',
      startIndex: Math.max(0, Math.min(startIndex, valid.length - 1)),
      items: valid.map(m => ({
        name: m.name || m.fileName || m.url,
        expectedFilename: m.fileName || m.name || '',
        url: m.url,
        instructions: m.prompt || (m.fileName ? `Скачайте файл: ${m.fileName}` : ''),
        downloaded: !!m.downloaded
      }))
    };
    try {
      const br = await api('/api/browser/open', { method: 'POST', body: JSON.stringify(payload) });
      if (br && br.ok) {
        const doneCnt = valid.filter(x => x.downloaded).length;
        showToast(`🌐 Открыт встроенный браузер STRATUM (${doneCnt}/${valid.length}) — файлы авто-сохраняются в ${br.destDir || targetDir}`);
        startWjBrowserWatcher(valid.length);
        return true;
      }
      showToast(`Не удалось открыть встроенный браузер: ${(br && br.error) || 'ошибка'}`);
    } catch (_) {
      showToast('Ошибка запуска встроенного браузера STRATUM');
    }
    return false;
  }

  const btnPlayerGoWj = document.getElementById('playerGoWabbajackBtn');
  if (btnPlayerGoWj) {
    btnPlayerGoWj.onclick = () => {
      switchView('nexus');
      loadNexusAccount(false);
      setTimeout(() => {
        const card = document.getElementById('wabbajackCard');
        if (card) card.scrollIntoView({ behavior: 'smooth', block: 'start' });
      }, 80);
    };
  }

  async function inspectWabbajackFromInputs() {
    const wjPath = (document.getElementById('wjPathInput')?.value || '').trim();
    const dlDir  = (document.getElementById('wjDownloadsInput')?.value || '').trim();
    if (!wjPath) { showToast('Укажите путь к файлу .wabbajack'); return; }
    const btn = document.getElementById('btnWjInspect');
    if (btn) btn.disabled = true;
    try {
      const r = await api('/api/wabbajack/inspect', {
        method: 'POST',
        body: JSON.stringify({ path: wjPath, downloadsDir: dlDir })
      });
      if (!r.ok) {
        showToast(`Ошибка чтения .wabbajack: ${r.error || 'неверный файл'}`);
        return;
      }
      lastWjInspect     = r;
      lastWjManualItems = Array.isArray(r.manualItems) ? r.manualItems : [];
      lastWjDestDir     = r.downloadsDestDir || dlDir || '';

      document.getElementById('wjPrevName').textContent = r.name || 'Wabbajack Modlist';
      document.getElementById('wjPrevGame').textContent = (r.engineId || 'SSE').toUpperCase();
      const verTag = r.expectedGameVersion ? ` • ${L('Версия игры', 'Game version')}: ${r.expectedGameVersion}` : '';
      document.getElementById('wjPrevMeta').textContent =
        `${L('Автор', 'Author')}: ${r.author || '—'} • v${r.version || '1.0'} • ${r.wabbajackGame || r.engineId}${verTag}`;
      const d = r.directives || {};
      const reusedTxt = r.localReused > 0 ? ` • ${L('Уже на диске', 'Local cache')}: ${r.localReused}` : '';
      const manTxt = r.manualArchives > 0 ? ` • ${L('Ручных', 'Manual')}: ${r.manualArchives}` : '';
      document.getElementById('wjPrevStats').textContent =
        `${L('Архивов', 'Archives')}: ${r.archiveTotal} (Nexus: ${r.nexusArchives}, HTTP: ${r.httpArchives}, CDN: ${r.cdnArchives}, Game: ${r.gameFileArchives}${manTxt}${reusedTxt}) • ${L('Объём', 'Size')}: ${formatBytes(r.totalDownloadBytes || 0)} • ${L('Директив', 'Directives')}: ${d.total || 0} (Octodiff: ${d.patchedFromArchive || 0}, Inline: ${(d.inlineFile || 0) + (d.remappedInlineFile || 0)})`;

      const browserQueue = getWjBrowserItems(lastWjManualItems);
      const doneManual = browserQueue.filter(x => x.downloaded).length;
      const btnPrevBr = document.getElementById('btnWjOpenBrowserPrev');
      if (btnPrevBr) {
        if (browserQueue.length > 0) {
          const baseLbl = (typeof i18n !== 'undefined' && i18n.t) ? i18n.t('wj.btnBrowser') : '🌐 Браузер для ручных';
          btnPrevBr.textContent = `${baseLbl} (${doneManual}/${browserQueue.length}${doneManual === browserQueue.length ? ' ✓' : ''})`;
          btnPrevBr.classList.remove('hidden');
        } else {
          btnPrevBr.classList.add('hidden');
        }
      }

      const list = document.getElementById('wjArchiveList');
      list.innerHTML = (r.archives || []).slice(0, 80).map((a, idx) =>
        `<div>${idx + 1}. <strong>${escHtml(a.modName || a.name)}</strong> <span style="opacity:.7">[${escHtml(a.sourceType)}${a.foundLocally ? ' • локально ✓' : ''}]</span> — ${formatBytes(a.sizeBytes || 0)}</div>`
      ).join('') + ((r.archiveTotal > 80) ? `<div style="opacity:.6">...и ещё ${r.archiveTotal - 80} архивов</div>` : '');
      document.getElementById('wjPreviewBox').classList.remove('hidden');
    } catch (_) {
      showToast('Не удалось разобрать файл .wabbajack');
    } finally {
      if (btn) btn.disabled = false;
    }
  }

  const btnWjOpenBrowserPrev = document.getElementById('btnWjOpenBrowserPrev');
  if (btnWjOpenBrowserPrev) {
    btnWjOpenBrowserPrev.onclick = () => openWabbajackDownloadBrowser(lastWjManualItems, lastWjDestDir, 0);
  }

  const btnWjProgBrowser = document.getElementById('btnWjProgBrowser');
  if (btnWjProgBrowser) {
    btnWjProgBrowser.onclick = () => openWabbajackDownloadBrowser(lastWjManualItems, lastWjDestDir, 0);
  }

  const btnWjBrowse = document.getElementById('btnWjBrowse');
  if (btnWjBrowse) {
    btnWjBrowse.onclick = async () => {
      try {
        const r = await api('/api/wabbajack/browse', { method: 'POST' });
        if (r.ok && r.path) {
          document.getElementById('wjPathInput').value = r.path;
          await inspectWabbajackFromInputs();
        }
      } catch (_) {}
    };
  }

  const btnWjBrowseDl = document.getElementById('btnWjBrowseDl');
  if (btnWjBrowseDl) {
    btnWjBrowseDl.onclick = async () => {
      try {
        const r = await api('/api/fork/browse', { method: 'POST' });
        if (r.ok && r.path) {
          document.getElementById('wjDownloadsInput').value = r.path;
          if ((document.getElementById('wjPathInput')?.value || '').trim()) {
            await inspectWabbajackFromInputs();
          }
        }
      } catch (_) {}
    };
  }

  const btnWjInspect = document.getElementById('btnWjInspect');
  if (btnWjInspect) btnWjInspect.onclick = inspectWabbajackFromInputs;

  function pollWabbajackProgress() {
    if (wjPollTimer) clearInterval(wjPollTimer);
    wjPollTimer = setInterval(async () => {
      try {
        const j = await api('/api/wabbajack/progress');
        const box = document.getElementById('wjProgressBox');
        const bar = document.getElementById('wjBarFill');
        const meta = document.getElementById('wjProgMeta');
        const errBox = document.getElementById('wjProgErrors');
        const doneRow = document.getElementById('wjDoneRow');
        const cancelBtn = document.getElementById('btnWjCancel');
        const progBrBtn = document.getElementById('btnWjProgBrowser');
        const resumeBtn = document.getElementById('btnWjResumeInstall');
        const openInstBtn = document.getElementById('btnWjOpenInstalled');
        if (!box) return;
        box.classList.remove('hidden');

        if (j.downloadsDestDir) lastWjDestDir = j.downloadsDestDir;
        if (Array.isArray(j.manualItems) && j.manualItems.length > 0) {
          lastWjManualItems = j.manualItems;
        }
        if (j.profileId) lastInstalledWjProfId = j.profileId;

        const browserQueue = getWjBrowserItems(lastWjManualItems);
        const doneManual = browserQueue.filter(x => x.downloaded).length;
        const pendingManual = browserQueue.length - doneManual;
        if (progBrBtn) {
          if (browserQueue.length > 0 && pendingManual > 0) {
            const baseLbl = (typeof i18n !== 'undefined' && i18n.t) ? i18n.t('wj.btnBrowser') : '🌐 Браузер для ручных';
            progBrBtn.textContent = `${baseLbl} (${doneManual}/${browserQueue.length})`;
            progBrBtn.classList.remove('hidden');
          } else {
            progBrBtn.classList.add('hidden');
          }
        }

        const pct = j.totalItems > 0 ? Math.min(100, Math.round((j.currentIndex / j.totalItems) * 100)) : (j.state === 'DONE' ? 100 : 12);
        bar.style.width = pct + '%';
        meta.textContent = `[${j.state}] ${j.currentIndex || 0}/${j.totalItems || '?'} • ${j.message || j.currentItem || ''}`;

        const errs = Array.isArray(j.errors) ? j.errors : [];
        const notes = [];
        if (pendingManual > 0) {
          notes.push(`🌐 Ожидают скачивания во встроенном браузере STRATUM: ${pendingManual} файл(ов) → сохраняются в ${lastWjDestDir || 'downloads'}`);
        }
        for (const e of errs.slice(0, 8)) notes.push(e);
        if (notes.length) {
          errBox.textContent = notes.join('\n');
          errBox.classList.remove('hidden');
        } else {
          errBox.classList.add('hidden');
        }

        if (!j.running && ['DONE', 'MANUAL_REQUIRED', 'AUTH_REQUIRED', 'PREMIUM_REQUIRED', 'RATE_LIMITED', 'ERROR', 'CANCELLED'].includes(j.state)) {
          clearInterval(wjPollTimer);
          wjPollTimer = null;
          if (cancelBtn) cancelBtn.classList.add('hidden');
          if (j.state === 'DONE') {
            bar.style.width = '100%';
            lastInstalledWjProfId = j.profileId || '';
            if (resumeBtn) resumeBtn.classList.add('hidden');
            if (openInstBtn) openInstBtn.classList.remove('hidden');
            doneRow.classList.remove('hidden');
            showToast(j.message || 'Сборка Wabbajack установлена!');
            await loadProfiles();
          } else if (j.state === 'MANUAL_REQUIRED') {
            bar.style.width = '100%';
            lastInstalledWjProfId = j.profileId || '';
            if (resumeBtn) resumeBtn.classList.remove('hidden');
            if (openInstBtn) openInstBtn.classList.add('hidden');
            doneRow.classList.remove('hidden');
            showToast(j.message || 'Докачайте ручные файлы во встроенном браузере и нажмите «Продолжить установку»!');
          } else {
            showToast(j.message || `Wabbajack: ${j.state}`);
          }
        }
      } catch (_) {}
    }, 600);
  }

  async function startWabbajackInstall(autoOpenBrowser) {
    const wjPath = (document.getElementById('wjPathInput')?.value || '').trim();
    const dlDir  = (document.getElementById('wjDownloadsInput')?.value || '').trim();
    if (!wjPath) { showToast('Сначала выберите файл .wabbajack'); return; }
    try {
      document.getElementById('wjDoneRow').classList.add('hidden');
      document.getElementById('btnWjCancel').classList.remove('hidden');
      document.getElementById('wjProgressBox').classList.remove('hidden');
      const r = await api('/api/wabbajack/install', {
        method: 'POST',
        body: JSON.stringify({ path: wjPath, downloadsDir: dlDir })
      });
      if (r.ok) {
        pollWabbajackProgress();
        if (autoOpenBrowser) {
          const pending = getWjBrowserItems(lastWjManualItems).filter(x => !x.downloaded);
          if (pending.length > 0 && lastWjDestDir) {
            await openWabbajackDownloadBrowser(lastWjManualItems, lastWjDestDir, 0);
          }
        }
      } else {
        showToast(`Не удалось запустить установку: ${r.error || ''}`);
      }
    } catch (_) {
      showToast('Ошибка запуска импорта Wabbajack');
    }
  }

  const btnWjInstall = document.getElementById('btnWjInstall');
  if (btnWjInstall) btnWjInstall.onclick = () => startWabbajackInstall(true);

  const btnWjResumeInstall = document.getElementById('btnWjResumeInstall');
  if (btnWjResumeInstall) btnWjResumeInstall.onclick = () => startWabbajackInstall(false);

  const btnWjCancel = document.getElementById('btnWjCancel');
  if (btnWjCancel) btnWjCancel.onclick = () => api('/api/wabbajack/cancel', { method: 'POST' }).catch(() => {});

  const btnWjOpen = document.getElementById('btnWjOpenInstalled');
  if (btnWjOpen) {
    btnWjOpen.onclick = async () => {
      if (lastInstalledWjProfId) {
        state.activeProfileId = lastInstalledWjProfId;
        saveLastProfile(lastInstalledWjProfId);
        renderProfileTabs();
        await loadLayers(true);
      }
      switchView('player');
    };
  }

  // ---- AUTO-LOCALIZATION & TRANSLATIONS AUTO-DOWNLOADER ----
  let transScanResult = null;
  let transSelectedIds = new Set();
  let transSearchQuery = '';
  let transLangTouched = false;
  let transPollTimer = null;
  const SUPPORTED_TRANS_LANGS = ['ru', 'de', 'pl', 'fr', 'es', 'it', 'zh-CN', 'ja'];

  function escHtml(str) {
    return String(str || '')
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
  }

  function formatShortDownloads(n) {
    const v = Number(n || 0);
    if (v >= 1000000) return (v / 1000000).toFixed(1) + 'M';
    if (v >= 1000) return (v / 1000).toFixed(1) + 'k';
    return String(v);
  }

  function syncTranslationsHeader() {
    const pill = document.getElementById('transProfilePill');
    if (pill) {
      const prof = state.profiles.find(p => p.id === state.activeProfileId);
      pill.textContent = prof ? `${prof.gameTag} • ${prof.name}` : (state.activeProfileId || '—');
    }
    const sel = document.getElementById('transLangSelect');
    if (sel && !transLangTouched) {
      const uiLang = i18n.currentCode || 'ru';
      sel.value = SUPPORTED_TRANS_LANGS.includes(uiLang) ? uiLang : 'ru';
    }
  }

  function resetTranslationsForProfileSwitch() {
    transScanResult = null;
    transSelectedIds.clear();
    syncTranslationsHeader();
    const card = document.getElementById('transProgressCard');
    if (card) card.classList.add('hidden');
    const stats = document.getElementById('transSummaryStats');
    if (stats) stats.textContent = t('trans.emptyHint');
    const list = document.getElementById('transCandidateList');
    if (list) list.innerHTML = `<div class="loading-state">${t('trans.idleState')}</div>`;
    updateTransInstallBtn();
  }

  function updateTransInstallBtn() {
    const btn = document.getElementById('btnTransInstall');
    if (!btn) return;
    const cnt = transSelectedIds.size;
    btn.disabled = (cnt === 0);
    btn.textContent = cnt > 0 ? t('trans.btn.installCount', { count: cnt }) : t('trans.btn.installZero');
  }

  function renderTranslationCandidates() {
    const list = document.getElementById('transCandidateList');
    const stats = document.getElementById('transSummaryStats');
    if (!list) return;
    if (!transScanResult) {
      if (stats) stats.textContent = t('trans.emptyHint');
      list.innerHTML = `<div class="loading-state">${t('trans.idleState')}</div>`;
      updateTransInstallBtn();
      return;
    }

    const sr = transScanResult;
    if (stats) {
      stats.textContent = t('trans.stats', {
        scanned: formatNumber(sr.scannedInstalledMods || 0),
        indexed: formatNumber(sr.indexedTranslations || 0),
        matched: formatNumber(sr.matchedCount || 0),
        installed: formatNumber(sr.installedTransCount || 0)
      }) + (sr.fromCache ? ` • ${t('trans.cachedTag')}` : '');
    }

    const q = transSearchQuery.trim().toLowerCase();
    const rows = (sr.candidates || []).filter(c => {
      if (!q) return true;
      return (c.sourceModName || '').toLowerCase().includes(q)
          || (c.transModName || '').toLowerCase().includes(q);
    });

    if (!rows.length) {
      list.innerHTML = `<div class="loading-state">${q ? t('arch.emptyFilter') : t('trans.noMatches')}</div>`;
      updateTransInstallBtn();
      return;
    }

    const frag = document.createDocumentFragment();
    rows.forEach(c => {
      const idKey = String(c.transModId);
      const checked = transSelectedIds.has(idKey);
      const row = document.createElement('div');
      row.className = 'trans-row' + (c.alreadyInstalled ? ' installed' : '');
      const matchBadge = (c.matchType === 'mod_id')
        ? `<span class="trans-pill id-match">${t('trans.match.id')}</span>`
        : `<span class="trans-pill title-match">${t('trans.match.title')}</span>`;
      const instBadge = c.alreadyInstalled
        ? `<span class="trans-pill done">${t('trans.badge.installed')}</span>`
        : '';
      const fmtVer = (v) => v ? ('v' + String(v).replace(/^v+/i, '')) : '';
      const srcSub = [fmtVer(c.sourceVersion), c.sourceModId ? `#${c.sourceModId}` : ''].filter(Boolean).join(' • ');
      const trSub = [fmtVer(c.transVersion), `#${c.transModId}`].filter(Boolean).join(' • ');

      row.innerHTML = `
        <input type="checkbox" class="trans-chk" ${checked ? 'checked' : ''} />
        <div class="trans-cell">
          <span class="trans-mod-name" title="${escHtml(c.sourceModName)}">${escHtml(c.sourceModName)}</span>
          <span class="trans-mod-sub">${escHtml(srcSub || c.sourceModFolder)}</span>
        </div>
        <div class="trans-arrow">→</div>
        <div class="trans-cell">
          <span class="trans-mod-name" title="${escHtml(c.transModName)}">${escHtml(c.transModName)}</span>
          <div class="trans-badges">
            ${matchBadge}
            ${instBadge}
            <span class="trans-pill dl">⬇ ${formatShortDownloads(c.downloads)}</span>
            <span class="trans-mod-sub">${escHtml(trSub)}</span>
          </div>
        </div>
        <button class="action-btn ghost small btn-trans-open" title="${escHtml(c.nexusUrl)}">↗ Nexus</button>
      `;

      const chk = row.querySelector('.trans-chk');
      chk.onchange = () => {
        if (chk.checked) transSelectedIds.add(idKey);
        else transSelectedIds.delete(idKey);
        updateTransInstallBtn();
      };
      row.querySelector('.btn-trans-open').onclick = () => {
        if (!c.nexusUrl) return;
        api('/api/system/open-folder', {
          method: 'POST',
          body: JSON.stringify({ target: 'nexus_mod', url: c.nexusUrl })
        }).catch(() => {});
      };
      frag.appendChild(row);
    });

    list.innerHTML = '';
    list.appendChild(frag);
    updateTransInstallBtn();
  }

  async function scanTranslations(bypassCache = false) {
    const sel = document.getElementById('transLangSelect');
    const lang = sel ? sel.value : 'ru';
    const list = document.getElementById('transCandidateList');
    const btnScan = document.getElementById('btnTransScan');
    const btnRef = document.getElementById('btnTransRefresh');
    if (btnScan) btnScan.disabled = true;
    if (btnRef) btnRef.disabled = true;
    if (list) list.innerHTML = `<div class="loading-state">${t('trans.scanning')}</div>`;
    try {
      const r = await api('/api/translations/scan', {
        method: 'POST',
        body: JSON.stringify({ profileId: state.activeProfileId, language: lang, bypassCache })
      });
      if (!r.ok) {
        if (list) list.innerHTML = `<div class="loading-state">${escHtml(r.error || t('trans.scanFail'))}</div>`;
        showToast(t('trans.scanFail'));
        return;
      }
      transScanResult = r;
      transSelectedIds.clear();
      (r.candidates || []).forEach(c => {
        if (!c.alreadyInstalled) transSelectedIds.add(String(c.transModId));
      });
      renderTranslationCandidates();
      showToast(t('trans.toast.scanned', { count: r.matchedCount || 0 }));
    } catch (e) {
      const msg = (e && String(e.message).includes('401')) ? t('nexus.toast.connectFirst') : t('trans.scanFail');
      if (list) list.innerHTML = `<div class="loading-state">${escHtml(msg)}</div>`;
      showToast(msg);
    } finally {
      if (btnScan) btnScan.disabled = false;
      if (btnRef) btnRef.disabled = false;
    }
  }

  async function pollTranslationJob() {
    try {
      const j = await api('/api/translations/job');
      const card = document.getElementById('transProgressCard');
      if (!card) return;
      if (!j.running && (!j.state || j.state === 'IDLE')) return;
      card.classList.remove('hidden');

      const pct = j.totalMods > 0
        ? Math.min(100, Math.round(((j.installedMods + j.failedMods) / j.totalMods) * 100))
        : (j.state === 'DONE' ? 100 : 10);
      document.getElementById('transBarFill').style.width = `${pct}%`;

      const meta = document.getElementById('transProgMeta');
      const cancelBtn = document.getElementById('btnTransCancel');
      const warnEl = document.getElementById('transProgWarnings');
      const errEl = document.getElementById('transProgErrors');

      if (j.warnings && j.warnings.length) {
        const cleanWarns = j.warnings.slice(0, 6).map(w => {
          const m1 = /^Quarantined\s+(.+?)\s+\(missing master:\s*(.+?)\)$/i.exec(w);
          if (m1) return `${m1[1]} (${t('trans.warn.missingMaster', { master: m1[2] })})`;
          const m2 = /^Quarantined\s+(.+?)\s+\(outdated version:\s*(\d+)\s+vs\s+(\d+)\s+records\)$/i.exec(w);
          if (m2) return `${m2[1]} (${t('trans.warn.outdated', { a: m2[2], b: m2[3] })})`;
          const m3 = /^Quarantined\s+(.+?)\s+\(ESL\/ESM flag mismatch\)$/i.exec(w);
          if (m3) return `${m3[1]} (${t('trans.warn.flagMismatch')})`;
          const m4 = /^Quarantined\s+(.+?)\s+\(native DLL blocked in translation layer\)$/i.exec(w);
          if (m4) return `${m4[1]} (${t('trans.warn.dllBlocked')})`;
          return w;
        });
        const extra = j.warnings.length > 6 ? ` (+${j.warnings.length - 6})` : '';
        warnEl.textContent = `${t('trans.warn.quarantined', { count: j.warnings.length })} ${cleanWarns.join(' • ')}${extra}`;
        warnEl.classList.remove('hidden');
      } else {
        warnEl.classList.add('hidden');
      }
      if (j.errors && j.errors.length) {
        errEl.textContent = j.errors.slice(0, 5).join(' | ');
        errEl.classList.remove('hidden');
      } else {
        errEl.classList.add('hidden');
      }

      if (j.state === 'DONE') {
        meta.textContent = t('trans.prog.done', { count: j.installedMods || 0, size: formatBytes(j.totalDownloadedBytes || 0) });
        if (cancelBtn) cancelBtn.classList.add('hidden');
        if (transPollTimer) { clearInterval(transPollTimer); transPollTimer = null; }
        showToast(t('trans.toast.done', { count: j.installedMods || 0 }));
        await loadLayers(true);
        if (transScanResult) await scanTranslations(false);
      } else if (['AUTH_REQUIRED', 'PREMIUM_REQUIRED', 'RATE_LIMITED', 'ERROR', 'CANCELLED'].includes(j.state)) {
        if (j.state === 'AUTH_REQUIRED') meta.textContent = t('nexus.err.auth');
        else if (j.state === 'PREMIUM_REQUIRED') meta.textContent = t('nexus.err.premium');
        else if (j.state === 'RATE_LIMITED') meta.textContent = t('nexus.err.rateLimit');
        else meta.textContent = `${j.state}: ${j.message || ''}`;
        if (cancelBtn) cancelBtn.classList.add('hidden');
        if (transPollTimer) { clearInterval(transPollTimer); transPollTimer = null; }
      } else {
        meta.textContent = `[${j.currentIndex || 0}/${j.totalMods || '?'}] ${j.currentModName || j.message || ''}`;
        if (cancelBtn) cancelBtn.classList.remove('hidden');
      }
    } catch (_) {}
  }

  async function checkRunningTranslationJob() {
    try {
      const j = await api('/api/translations/job');
      if (j && (j.running || (j.state && j.state !== 'IDLE' && j.totalMods > 0))) {
        pollTranslationJob();
        if (j.running && !transPollTimer) transPollTimer = setInterval(pollTranslationJob, 600);
      }
    } catch (_) {}
  }

  const selTransLang = document.getElementById('transLangSelect');
  if (selTransLang) selTransLang.onchange = () => { transLangTouched = true; };

  const btnTransScan = document.getElementById('btnTransScan');
  if (btnTransScan) btnTransScan.onclick = () => scanTranslations(false);

  const btnTransRefresh = document.getElementById('btnTransRefresh');
  if (btnTransRefresh) btnTransRefresh.onclick = () => scanTranslations(true);

  const inpTransSearch = document.getElementById('transSearchInput');
  if (inpTransSearch) {
    inpTransSearch.oninput = (e) => {
      transSearchQuery = e.target.value || '';
      renderTranslationCandidates();
    };
  }

  const btnTransAll = document.getElementById('btnTransSelectAll');
  if (btnTransAll) {
    btnTransAll.onclick = () => {
      if (!transScanResult) return;
      const q = transSearchQuery.trim().toLowerCase();
      (transScanResult.candidates || []).forEach(c => {
        if (!q || (c.sourceModName || '').toLowerCase().includes(q) || (c.transModName || '').toLowerCase().includes(q)) {
          transSelectedIds.add(String(c.transModId));
        }
      });
      renderTranslationCandidates();
    };
  }

  const btnTransNone = document.getElementById('btnTransSelectNone');
  if (btnTransNone) {
    btnTransNone.onclick = () => {
      transSelectedIds.clear();
      renderTranslationCandidates();
    };
  }

  const btnTransInstall = document.getElementById('btnTransInstall');
  if (btnTransInstall) {
    btnTransInstall.onclick = async () => {
      if (!transScanResult || !transSelectedIds.size) return;
      const sel = document.getElementById('transLangSelect');
      const lang = sel ? sel.value : 'ru';
      const items = (transScanResult.candidates || [])
        .filter(c => transSelectedIds.has(String(c.transModId)))
        .map(c => ({
          transModId: c.transModId,
          transModName: c.transModName,
          domainName: c.domainName,
          sourceModName: c.sourceModName,
          sourceVersion: c.sourceVersion,
          sourceModId: c.sourceModId
        }));
      if (!items.length) return;
      try {
        const r = await api('/api/translations/install', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, language: lang, items })
        });
        if (r.ok) {
          document.getElementById('transProgressCard').classList.remove('hidden');
          if (transPollTimer) clearInterval(transPollTimer);
          pollTranslationJob();
          transPollTimer = setInterval(pollTranslationJob, 600);
        }
      } catch (e) {
        const msg = (e && String(e.message).includes('401')) ? t('nexus.toast.connectFirst') : t('trans.scanFail');
        showToast(msg);
      }
    };
  }

  const btnTransCancel = document.getElementById('btnTransCancel');
  if (btnTransCancel) btnTransCancel.onclick = () => api('/api/translations/job/cancel', { method: 'POST' }).catch(() => {});

  const btnTransFwd = document.getElementById('btnTransForward');
  if (btnTransFwd) {
    btnTransFwd.onclick = async () => {
      const sel = document.getElementById('transLangSelect');
      const lang = sel ? sel.value : 'ru';
      btnTransFwd.disabled = true;
      showToast(t('trans.toast.forwardStart'));
      try {
        const r = await api('/api/translations/forward-strings', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId, language: lang })
        });
        if (r && r.ok) {
          const msg = t('trans.toast.forwardDone', {
            strings: formatNumber(r.stringsForwarded || 0),
            plugins: formatNumber(r.pluginsPatched || 0),
            tags: formatNumber(r.sorterTagsPreserved || 0),
            ms: formatNumber(r.elapsedMs || 0)
          });
          showToast(msg);
          const card = document.getElementById('transProgressCard');
          if (card) {
            card.classList.remove('hidden');
            document.getElementById('transBarFill').style.width = '100%';
            document.getElementById('transProgMeta').textContent = msg;
            document.getElementById('btnTransCancel').classList.add('hidden');
            document.getElementById('transProgErrors').classList.add('hidden');
          }
          await loadLayers(true);
        } else {
          showToast(t('trans.scanFail'));
        }
      } catch (_) {
        showToast(t('trans.scanFail'));
      } finally {
        btnTransFwd.disabled = false;
      }
    };
  }

  const btnTransClear = document.getElementById('btnTransClear');
  if (btnTransClear) {
    btnTransClear.onclick = async () => {
      try {
        const r = await api('/api/translations/clear', {
          method: 'POST',
          body: JSON.stringify({ profileId: state.activeProfileId })
        });
        if (r.ok) {
          showToast(t('trans.toast.cleared', { count: r.removedCount || 0 }));
          await loadLayers(true);
          if (transScanResult && transScanResult.candidates) {
            transScanResult.candidates.forEach(c => { c.alreadyInstalled = false; });
            transScanResult.installedTransCount = 0;
            renderTranslationCandidates();
          }
        }
      } catch (_) {}
    };
  }

  // ---- LIVE TELEMETRY LOOP ----
  function renderChart(arr1, arr2) {
    const w = 260, h = 108;
    const toPath = (arr) => {
      if (!arr || arr.length < 2) return { line: '', area: '' };
      const maxVal = Math.max(1000, ...arr);
      const pts = arr.map((v, i) => {
        const x = (i / (arr.length - 1)) * w;
        const y = h - Math.max(4, Math.min(h - 6, (v / maxVal) * (h - 10)));
        return [x.toFixed(1), y.toFixed(1)];
      });
      const line = 'M ' + pts.map(p => `${p[0]},${p[1]}`).join(' L ');
      const area = `${line} L ${w},${h} L 0,${h} Z`;
      return { line, area };
    };
    const p1 = toPath(arr1);
    const p2 = toPath(arr2);
    document.getElementById('chartLine1').setAttribute('d', p1.line);
    document.getElementById('chartArea1').setAttribute('d', p1.area);
    document.getElementById('chartLine2').setAttribute('d', p2.line);
    document.getElementById('chartArea2').setAttribute('d', p2.area);
  }

  function localizedVerifyDetail(tel) {
    const code = tel.verifyCode || 'ready';
    if (code === 'verified') {
      const mbps = tel.verifyThroughputMBs > 0 ? tel.verifyThroughputMBs : 2850;
      const dedup = Number(tel.verifyDedupSavedMB || 0).toFixed(1);
      return t('ring.detail.verified', { mbps, dedup });
    }
    if (code === 'scanning') return t('ring.detail.scanning');
    if (code === 'warning') return t('ring.detail.warning');
    return t('ring.detail.ready');
  }

  function applyTelemetryToDom(tel) {
    if (typeof tel.cleanTestMode === 'boolean') {
      state.cleanTestMode = tel.cleanTestMode;
      syncCleanTestUI();
    }
    const ks = tel.kernelState || 'STANDBY';
    const stEl = document.getElementById('kernelStateText');
    stEl.textContent = t(`kernel.state.${ks.toLowerCase()}`);
    stEl.className = ks === 'ACTIVE' ? 'state-active' : (ks === 'DEPLOYING' ? 'state-deploying' : 'state-standby');

    const dock = document.getElementById('launchDock');
    const lLbl = document.getElementById('launchLabel');
    const lSub = document.getElementById('launchSub');
    if (ks === 'ACTIVE') {
      dock.dataset.state = 'active';
      lLbl.textContent = t('launch.btn.active');
      const exeTag = tel.runningGameExe ? `${tel.runningGameExe} • ` : '';
      lSub.textContent = `${exeTag}PID ${tel.fo4Pid} • ${tel.fo4RamMB} MB • ${formatUptime(tel.uptimeSec)}`;
      document.getElementById('telRam').textContent = `${tel.fo4RamMB} MB`;
      document.getElementById('kernelSubText').textContent = t('kernel.sub.live', { ram: tel.fo4RamMB });
    } else if (ks === 'DEPLOYING') {
      dock.dataset.state = 'deploying';
      lLbl.textContent = t('launch.btn.deploying');
      lSub.textContent = `${t('kernel.sub.deploying', { uptime: formatUptime(tel.uptimeSec) })} • ${L('клик — стоп', 'click to stop')}`;
      document.getElementById('telRam').textContent = t('launch.tel.init');
    } else {
      dock.dataset.state = 'standby';
      lLbl.textContent = t('launch.btn.standby');
      lSub.textContent = state.cleanTestMode ? t('fork.clean.launchSub') : t('launch.sub.standby');
      document.getElementById('telRam').textContent = t('launch.tel.idle');
      document.getElementById('kernelSubText').textContent = t('kernel.sub.ready');
    }

    // Integrity Ring update
    const circ = 351.86;
    const pct = Math.max(0, Math.min(100, Number(tel.verifyPercent ?? 100)));
    const arc = document.getElementById('ringArc');
    arc.setAttribute('stroke-dashoffset', String(circ * (1 - pct / 100)));
    arc.setAttribute('stroke', tel.verifyStatus === 'WARNING' ? 'url(#ringGradAmber)' : 'url(#ringGradCyan)');
    document.querySelector('.ring-svg').classList.toggle('spinning', tel.verifyStatus === 'SCANNING');
    document.getElementById('ringPct').textContent = tel.verifyStatus === 'SCANNING' ? '...' : `${pct}%`;

    const localizedStatus = t(`ring.status.${tel.verifyStatus || 'READY'}`);
    const localizedDetail = localizedVerifyDetail(tel);
    document.getElementById('ringPill').textContent = localizedStatus;
    document.getElementById('ringSub').textContent = tel.verifyStatus === 'SCANNING' ? t('ring.sub.scanning') : t('ring.sub.click');
    document.getElementById('ringFoot').textContent = localizedDetail;
    document.getElementById('packLiveStatus').textContent = localizedStatus;
    document.getElementById('packLiveMeta').textContent = localizedDetail;

    renderChart(tel.chartPrimary, tel.chartSecondary);
    document.body.classList.toggle('game-running', tel.kernelState === 'ACTIVE');
    if (tel.hw) applyHardwareTelemetry(tel.hw);
  }

  // ---- LIVE HARDWARE TELEMETRY WIDGET + ULTRA-LOW-GPU REACTIVE OSCILLOSCOPE ----
  const hwLive = { cpu: 0, ram: 0, gpu: 0, vram: 0, vramHist: new Array(28).fill(6), cpuHist: new Array(28).fill(4), phase: 0, timerId: 0 };
  function setHwBar(fillId, pct) {
    const el = document.getElementById(fillId);
    if (!el) return;
    const p = Math.max(0, Math.min(100, Number(pct || 0)));
    el.style.width = `${p}%`;
    el.classList.toggle('lvl-warm', p >= 65 && p < 85);
    el.classList.toggle('lvl-hot', p >= 85);
  }
  function drawHwWaveFrame() {
    if (document.hidden || document.body.classList.contains('game-running')) return;
    const canvas = document.getElementById('hwWaveCanvas');
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    if (!ctx) return;

    const reduced = state.settings && state.settings.animations === 'reduced';
    const energy = Math.max(hwLive.vram, hwLive.gpu, hwLive.cpu) / 100;
    const step = reduced ? 0.08 : (0.22 + energy * 0.62);
    hwLive.phase += step;

    const w = canvas.width, h = canvas.height;
    ctx.clearRect(0, 0, w, h);

    // Subtle center gridline
    ctx.strokeStyle = 'rgba(148, 163, 184, 0.12)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(0, h * 0.5); ctx.lineTo(w, h * 0.5);
    ctx.stroke();

    // Secondary CPU wave (emerald, zero shadowBlur)
    const cpuAmp = 2 + (hwLive.cpu / 100) * 6.5;
    ctx.strokeStyle = 'rgba(52, 211, 153, 0.58)';
    ctx.lineWidth = 1.2;
    ctx.beginPath();
    for (let x = 0; x <= w; x += 4) {
      const tNorm = x / w;
      const histIdx = Math.min(hwLive.cpuHist.length - 1, Math.floor(tNorm * hwLive.cpuHist.length));
      const baseY = h - 3 - (hwLive.cpuHist[histIdx] / 100) * (h - 8);
      const ripple = Math.sin(tNorm * 9 - hwLive.phase * 1.1) * (reduced ? 0.5 : cpuAmp * 0.45);
      const y = Math.max(2, Math.min(h - 2, baseY + ripple));
      if (x === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    ctx.stroke();

    // Primary VRAM + GPU live energy wave (fast double-stroke glow, ZERO GPU shadowBlur!)
    const vPeak = Math.max(hwLive.vram, hwLive.gpu);
    const col = vPeak >= 85 ? '#fb7185' : (vPeak >= 65 ? '#fbbf24' : '#38bdf8');
    const haloCol = vPeak >= 85 ? 'rgba(244,63,94,0.28)' : (vPeak >= 65 ? 'rgba(251,191,36,0.26)' : 'rgba(56,189,248,0.26)');
    const fillCol = vPeak >= 85 ? 'rgba(244,63,94,0.16)' : (vPeak >= 65 ? 'rgba(251,191,36,0.14)' : 'rgba(56,189,248,0.14)');
    const vAmp = 2 + (vPeak / 100) * 7.5;

    ctx.beginPath();
    for (let x = 0; x <= w; x += 4) {
      const tNorm = x / w;
      const histIdx = Math.min(hwLive.vramHist.length - 1, Math.floor(tNorm * hwLive.vramHist.length));
      const baseY = h - 3 - (hwLive.vramHist[histIdx] / 100) * (h - 7);
      const ripple = Math.sin(tNorm * 11 + hwLive.phase * 1.45) * (reduced ? 0.5 : vAmp * 0.45)
                   + Math.cos(tNorm * 5 - hwLive.phase * 0.85) * (reduced ? 0.25 : vAmp * 0.2);
      const y = Math.max(2, Math.min(h - 2, baseY + ripple));
      if (x === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    ctx.strokeStyle = haloCol;
    ctx.lineWidth = 4;
    ctx.stroke();
    ctx.strokeStyle = col;
    ctx.lineWidth = 1.6;
    ctx.stroke();

    ctx.lineTo(w, h);
    ctx.lineTo(0, h);
    ctx.closePath();
    ctx.fillStyle = fillCol;
    ctx.fill();
  }
  function applyHardwareTelemetry(hw) {
    const cpu = Math.max(0, Math.min(100, Number(hw.cpuPercent || 0)));
    const ram = Math.max(0, Math.min(100, Number(hw.ramPercent || 0)));
    const gpu = Math.max(0, Math.min(100, Number(hw.gpuPercent || 0)));
    const vram = Math.max(0, Math.min(100, Number(hw.vramPercent || 0)));
    hwLive.cpu = cpu; hwLive.ram = ram; hwLive.gpu = gpu; hwLive.vram = vram;
    hwLive.vramHist.push(Math.max(4, vram));
    if (hwLive.vramHist.length > 28) hwLive.vramHist.shift();
    hwLive.cpuHist.push(Math.max(4, cpu));
    if (hwLive.cpuHist.length > 28) hwLive.cpuHist.shift();

    const gbUnit = t('sidebar.hwGb') || 'GB';
    const gpuTag = document.getElementById('hwGpuName');
    if (gpuTag) {
      gpuTag.textContent = hw.gpuShortName || (hw.gpuAvailable ? 'GPU' : 'N/A');
      gpuTag.title = hw.gpuName || '';
    }
    const vramVal = document.getElementById('hwVramVal');
    if (vramVal) {
      if (hw.vramTotalMB > 0) {
        const uGb = (hw.vramUsedMB / 1024).toFixed(1);
        const tGb = (hw.vramTotalMB / 1024).toFixed(0);
        vramVal.textContent = `${uGb}/${tGb} ${gbUnit} · ${vram}%`;
      } else {
        vramVal.textContent = `${vram}%`;
      }
    }
    const gpuVal = document.getElementById('hwGpuVal');
    if (gpuVal) gpuVal.textContent = `${gpu}%`;
    const cpuVal = document.getElementById('hwCpuVal');
    if (cpuVal) cpuVal.textContent = `${cpu}%`;
    const ramVal = document.getElementById('hwRamVal');
    if (ramVal) {
      if (hw.ramTotalMB > 0) {
        const ru = (hw.ramUsedMB / 1024).toFixed(1);
        const rt = Math.round(hw.ramTotalMB / 1024);
        ramVal.textContent = `${ru}/${rt} ${gbUnit} · ${ram}%`;
      } else {
        ramVal.textContent = `${ram}%`;
      }
    }

    setHwBar('hwVramFill', vram);
    setHwBar('hwGpuFill', gpu);
    setHwBar('hwCpuFill', cpu);
    setHwBar('hwRamFill', ram);

    const peak = Math.max(vram, gpu, cpu, ram);
    const card = document.getElementById('hwLiveWidget');
    if (card) {
      card.classList.toggle('hw-warm', peak >= 65 && peak < 85);
      card.classList.toggle('hw-hot', peak >= 85);
    }
    if (!hwLive.timerId) {
      drawHwWaveFrame();
      // 9 FPS eco interval (no 144Hz requestAnimationFrame compositor wakeups -> ~0-1% GPU!)
      hwLive.timerId = setInterval(drawHwWaveFrame, 110);
    }
  }

  let _telHiddenSkip = 0;
  async function pollTelemetry(forceNow = false) {
    if (!forceNow && document.hidden) {
      _telHiddenSkip = (_telHiddenSkip + 1) % 5;
      if (_telHiddenSkip !== 0) return;
    } else {
      _telHiddenSkip = 0;
    }
    try {
      const tel = await api('/api/telemetry');
      state.lastTelemetry = tel;
      applyTelemetryToDom(tel);
    } catch (_) {}
  }
  document.addEventListener('visibilitychange', () => {
    if (!document.hidden) pollTelemetry(true);
  });

  // ---- FEEDBACK / BUG REPORT MODAL (api.stratum-core.com -> private R2 stratum-feedback) ----
  let fbCategory = 'bug';
  let fbPreviewOpen = false;
  function resetShellScroll() {
    window.scrollTo(0, 0);
    if (document.documentElement) document.documentElement.scrollTop = 0;
    if (document.body) document.body.scrollTop = 0;
    const sh = document.getElementById('monolithShell');
    if (sh) sh.scrollTop = 0;
  }
  function buildFeedbackRequestBody() {
    return {
      category: fbCategory,
      message: (document.getElementById('fbMessageInput')?.value || '').trim(),
      contact: (document.getElementById('fbContactInput')?.value || '').trim(),
      includeDiagnostics: Boolean(document.getElementById('fbIncludeDiagChk')?.checked),
      profileId: state.activeProfileId || '',
      uiMode: state.mode || 'player',
      activeView: state.view || '',
      jsErrors: recentJsErrors.slice(-5)
    };
  }
  async function refreshFeedbackPreview() {
    const pre = document.getElementById('fbPreviewBox');
    const btn = document.getElementById('fbPreviewToggleBtn');
    if (!pre || !btn) return;
    btn.textContent = fbPreviewOpen ? t('feedback.previewHide') : t('feedback.previewShow');
    if (!fbPreviewOpen) {
      pre.classList.add('hidden');
      return;
    }
    pre.classList.remove('hidden');
    pre.textContent = t('feedback.previewLoading');
    try {
      const r = await api('/api/feedback/preview', {
        method: 'POST',
        body: JSON.stringify(buildFeedbackRequestBody())
      });
      if (r && r.ok && r.payload) {
        pre.textContent = JSON.stringify(r.payload, null, 2);
      } else {
        pre.textContent = '{}';
      }
    } catch (_) {
      pre.textContent = '{}';
    }
  }
  function openFeedbackModal() {
    closeOtaModal();
    resetShellScroll();
    fbPreviewOpen = false;
    const pre = document.getElementById('fbPreviewBox');
    if (pre) { pre.classList.add('hidden'); pre.textContent = ''; }
    const prevBtn = document.getElementById('fbPreviewToggleBtn');
    if (prevBtn) prevBtn.textContent = t('feedback.previewShow');
    document.getElementById('fbFormPane').classList.remove('hidden');
    document.getElementById('fbSuccessPane').classList.add('hidden');
    const subBtn = document.getElementById('fbSubmitBtn');
    if (subBtn) { subBtn.classList.remove('hidden'); subBtn.disabled = false; subBtn.textContent = t('feedback.btnSend'); }
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('feedbackStage');
    st.classList.add('open');
    st.setAttribute('aria-hidden', 'false');
    setTimeout(() => {
      resetShellScroll();
      try { document.getElementById('fbMessageInput')?.focus({ preventScroll: true }); } catch (_) {}
      resetShellScroll();
    }, 180);
  }
  function closeFeedbackModal() {
    const st = document.getElementById('feedbackStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
    const otaOpen = document.getElementById('otaStage')?.classList.contains('open');
    if (!state.settingsOpen && !state.forkModalOpen && !otaOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    resetShellScroll();
  }
  document.getElementById('topFeedbackBtn')?.addEventListener('click', openFeedbackModal);
  document.getElementById('btnOpenFeedbackFromSettings')?.addEventListener('click', () => {
    if (typeof closeSettings === 'function') closeSettings();
    setTimeout(openFeedbackModal, 80);
  });
  document.getElementById('fbCloseBtn')?.addEventListener('click', closeFeedbackModal);
  document.getElementById('fbCancelBtn')?.addEventListener('click', closeFeedbackModal);
  document.getElementById('feedbackBackdrop')?.addEventListener('click', closeFeedbackModal);
  document.getElementById('fbPreviewToggleBtn')?.addEventListener('click', () => {
    fbPreviewOpen = !fbPreviewOpen;
    refreshFeedbackPreview();
  });
  document.getElementById('fbIncludeDiagChk')?.addEventListener('change', () => {
    if (fbPreviewOpen) refreshFeedbackPreview();
  });
  document.querySelectorAll('[data-fb-cat]').forEach(btn => {
    btn.onclick = () => {
      fbCategory = btn.dataset.fbCat || 'bug';
      document.querySelectorAll('[data-fb-cat]').forEach(b => b.classList.toggle('active', b === btn));
      if (fbPreviewOpen) refreshFeedbackPreview();
    };
  });
  document.getElementById('fbCopyTicketBtn')?.addEventListener('click', () => {
    const code = document.getElementById('fbTicketIdCode')?.textContent || '';
    if (code && navigator.clipboard) {
      navigator.clipboard.writeText(code).then(() => showToast(t('feedback.toastCopied', { id: code }))).catch(() => {});
    }
  });
  document.getElementById('fbSubmitBtn')?.addEventListener('click', async () => {
    const msgEl = document.getElementById('fbMessageInput');
    const payload = buildFeedbackRequestBody();
    if (payload.message.length < 3) {
      showToast(t('feedback.toastTooShort'));
      return;
    }
    const subBtn = document.getElementById('fbSubmitBtn');
    subBtn.disabled = true;
    subBtn.textContent = t('feedback.btnSending');
    try {
      const r = await api('/api/feedback/send', {
        method: 'POST',
        body: JSON.stringify(payload)
      });
      if (r && r.ok && r.ticketId) {
        if (msgEl) msgEl.value = '';
        fbPreviewOpen = false;
        document.getElementById('fbPreviewBox')?.classList.add('hidden');
        document.getElementById('fbTicketIdCode').textContent = r.ticketId;
        document.getElementById('fbFormPane').classList.add('hidden');
        document.getElementById('fbSuccessPane').classList.remove('hidden');
        subBtn.classList.add('hidden');
        showToast(t('feedback.toastSent', { id: r.ticketId }));
      } else {
        showToast(t('feedback.toastFail'));
        subBtn.disabled = false;
        subBtn.textContent = t('feedback.btnSend');
      }
    } catch (_) {
      showToast(t('feedback.toastNetFail'));
      subBtn.disabled = false;
      subBtn.textContent = t('feedback.btnSend');
    }
  });

  // ---- OVER-THE-AIR (OTA) AUTO-UPDATER (ALWAYS-VISIBLE TOPBAR BUTTON) ----
  let latestOtaInfo = null;
  let otaCheckBusy = false;

  function syncTopUpdatePill() {
    const pill = document.getElementById('topUpdatePill');
    const ic   = document.getElementById('topUpdatePillIcon');
    const ver  = document.getElementById('topUpdatePillVer');
    if (!pill || !ver) return;
    pill.classList.remove('hidden');
    if (otaCheckBusy) {
      if (ic) ic.textContent = '⏳';
      ver.textContent = t('ota.pillChecking');
      return;
    }
    if (latestOtaInfo && latestOtaInfo.ok && latestOtaInfo.updateAvailable) {
      pill.classList.add('has-update');
      if (ic) ic.textContent = '⬆';
      ver.textContent = t('ota.pillUpdate', { ver: latestOtaInfo.latestVersion });
      pill.title = t('ota.pillUpdateTip', { ver: latestOtaInfo.latestVersion });
    } else {
      pill.classList.remove('has-update');
      if (ic) ic.textContent = '↻';
      const curV = (latestOtaInfo && latestOtaInfo.currentVersion) || (state.systemInfo && state.systemInfo.stratumSemver) || '';
      ver.textContent = curV ? t('ota.pillUpdatesVer', { ver: curV }) : t('ota.pillUpdates');
      pill.title = t('ota.pillUpdatesTip');
    }
  }

  function openOtaModal(info) {
    if (!info) return;
    closeFeedbackModal();
    resetShellScroll();
    latestOtaInfo = info;
    const hasNew = Boolean(info.ok && info.updateAvailable);
    document.getElementById('otaModalTitle').textContent = hasNew
      ? t('ota.titleNew', { ver: info.latestVersion })
      : t('ota.titleCurrent', { ver: info.currentVersion });
    document.getElementById('otaModalSub').textContent = t('ota.modalSub', {
      channel: info.channel || 'beta',
      date: (info.publishedAt || '').slice(0, 10) || '—'
    });
    document.getElementById('otaVerBadge').textContent = hasNew
      ? `v${info.currentVersion} → v${info.latestVersion}`
      : t('ota.verCurrent', { ver: info.currentVersion });
    document.getElementById('otaSizeBadge').textContent = info.sizeBytes ? formatBytes(info.sizeBytes) : '—';
    document.getElementById('otaShaBadge').textContent = info.sha256 ? `SHA-256: ${info.sha256.slice(0, 12)}...` : 'SHA-256 CNG';
    const rawLang = (i18n && i18n.currentCode) ? String(i18n.currentCode) : 'en';
    const shortLang = rawLang.split('-')[0].toLowerCase();
    const localizedOtaNotes = info.changelogByLang && (info.changelogByLang[rawLang] || info.changelogByLang[shortLang]);
    document.getElementById('otaChangelogBox').textContent = localizedOtaNotes || (isRuUi() ? info.changelogRu : info.changelogEn) || info.changelogRu || info.changelogEn || t('ota.defaultChangelog');
    document.getElementById('otaProgWrap').classList.add('hidden');
    const applyBtn = document.getElementById('otaApplyBtn');
    const laterBtn = document.getElementById('otaLaterBtn');
    if (applyBtn) {
      if (hasNew) {
        applyBtn.classList.remove('hidden');
        applyBtn.disabled = false;
        applyBtn.textContent = t('ota.btnApplyVer', { ver: info.latestVersion });
      } else {
        applyBtn.classList.add('hidden');
      }
    }
    if (laterBtn) laterBtn.textContent = hasNew ? t('ota.btnLater') : t('ota.btnClose');
    document.getElementById('monolithShell').classList.add('settings-open');
    const st = document.getElementById('otaStage');
    st.classList.add('open');
    st.setAttribute('aria-hidden', 'false');
    resetShellScroll();
  }
  function closeOtaModal() {
    const st = document.getElementById('otaStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
    const fbOpen = document.getElementById('feedbackStage')?.classList.contains('open');
    if (!state.settingsOpen && !state.forkModalOpen && !fbOpen) {
      document.getElementById('monolithShell').classList.remove('settings-open');
    }
    resetShellScroll();
  }
  document.getElementById('otaCloseBtn')?.addEventListener('click', closeOtaModal);
  document.getElementById('otaLaterBtn')?.addEventListener('click', closeOtaModal);
  document.getElementById('otaBackdrop')?.addEventListener('click', closeOtaModal);
  document.addEventListener('keydown', e => {
    if (e.key === 'Escape') {
      if (document.getElementById('feedbackStage')?.classList.contains('open')) closeFeedbackModal();
      if (document.getElementById('otaStage')?.classList.contains('open')) closeOtaModal();
    }
  });
  document.getElementById('topUpdatePill')?.addEventListener('click', () => {
    if (latestOtaInfo && latestOtaInfo.ok && latestOtaInfo.updateAvailable) {
      openOtaModal(latestOtaInfo);
    } else {
      checkOtaUpdates(true);
    }
  });

  async function checkOtaUpdates(interactive = false) {
    if (otaCheckBusy) return;
    otaCheckBusy = true;
    syncTopUpdatePill();
    try {
      const r = await api('/api/updater/check');
      otaCheckBusy = false;
      if (r && r.ok) {
        latestOtaInfo = r;
        syncTopUpdatePill();
        if (interactive) {
          openOtaModal(r);
          if (!r.updateAvailable) {
            showToast(t('ota.toastLatest', { ver: r.currentVersion }));
          }
        }
      } else {
        syncTopUpdatePill();
        if (interactive) showToast(t('ota.toastUnreachable'));
      }
    } catch (_) {
      otaCheckBusy = false;
      syncTopUpdatePill();
      if (interactive) showToast(t('ota.toastFailed'));
    }
  }
  document.getElementById('btnCheckUpdatesNow')?.addEventListener('click', () => checkOtaUpdates(true));
  document.getElementById('btnOpenGithub')?.addEventListener('click', () => {
    api('/api/system/open-folder', { method: 'POST', body: JSON.stringify({ target: 'external_url', url: 'https://github.com/Stratum-Core-Dev/stratum' }) }).catch(() => {});
  });
  document.getElementById('btnOpenSupport')?.addEventListener('click', () => {
    api('/api/system/open-folder', { method: 'POST', body: JSON.stringify({ target: 'external_url', url: 'https://stratum-core.com/#support' }) }).catch(() => {});
  });
  i18n.onChange(() => {
    syncTopUpdatePill();
    updateSidebarLiveSummary();
    loadProfileStorage();
    loadEngineDoctor();
    if (latestOtaInfo && document.getElementById('otaStage')?.classList.contains('open')) {
      openOtaModal(latestOtaInfo);
    }
  });
  syncTopUpdatePill();

  document.getElementById('otaApplyBtn')?.addEventListener('click', async () => {
    if (!latestOtaInfo || !latestOtaInfo.downloadUrl || !latestOtaInfo.sha256) return;
    const btn = document.getElementById('otaApplyBtn');
    const wrap = document.getElementById('otaProgWrap');
    const fill = document.getElementById('otaBarFill');
    const txt  = document.getElementById('otaProgTxt');
    btn.disabled = true;
    btn.textContent = t('ota.btnUpdating');
    wrap.classList.remove('hidden');
    txt.textContent = t('ota.progDownloading');
    try {
      const r = await api('/api/updater/apply', {
        method: 'POST',
        body: JSON.stringify({
          downloadUrl: latestOtaInfo.downloadUrl,
          sha256: latestOtaInfo.sha256,
          version: latestOtaInfo.latestVersion,
          channel: latestOtaInfo.channel || 'beta',
          sizeBytes: latestOtaInfo.sizeBytes || 0,
          signature: latestOtaInfo.signature || ''
        })
      });
      if (!r || !r.ok) {
        const errCode = (r && r.error) ? r.error : 'start_failed';
        if (errCode === 'game_running_close_before_update') {
          const ex = (r && r.runningExe) ? r.runningExe : 'game';
          txt.textContent = isRuUi()
            ? `⚠ Сначала закройте запущенную игру (${ex}), чтобы безопасно обновить VFS DLL.`
            : `⚠ Please close the running game (${ex}) first so StratumVFS_x64.dll can update cleanly.`;
        } else if (errCode === 'invalid_ota_signature') {
          txt.textContent = isRuUi()
            ? '🛡 Криптоподпись манифеста OTA не прошла проверку (обновление отклонено).'
            : '🛡 OTA manifest cryptographic signature verification failed (update rejected).';
        } else {
          txt.textContent = `⚠ ${errCode}`;
        }
        btn.disabled = false;
        btn.textContent = t('ota.btnRetry');
        return;
      }
      while (true) {
        await new Promise(res => setTimeout(res, 220));
        const st = await api('/api/updater/status');
        const pct = st.totalBytes > 0 ? Math.min(100, Math.round((st.downloadedBytes / st.totalBytes) * 100)) : 0;
        if (st.phase === 'downloading') {
          fill.style.width = `${Math.max(pct, 5)}%`;
          txt.textContent = `⬇ ${formatBytes(st.downloadedBytes)} / ${st.totalBytes ? formatBytes(st.totalBytes) : '?'} (${pct}%) • ${(Number(st.speedMBs || 0) / 10).toFixed(1)} MB/s`;
        } else if (st.phase === 'verifying') {
          fill.style.width = '90%';
          txt.textContent = t('ota.progVerifying');
        } else if (st.phase === 'extracting' || st.phase === 'staging') {
          fill.style.width = '96%';
          txt.textContent = t('ota.progStaging');
        } else if (st.done) {
          if (st.ok) {
            fill.style.width = '100%';
            txt.textContent = t('ota.progVerified');
          } else {
            txt.textContent = `⚠ ${st.error || 'Update failed'}`;
            btn.disabled = false;
            btn.textContent = t('ota.btnRetry');
          }
          break;
        }
      }
    } catch (_) {
      txt.textContent = t('ota.progError');
      btn.disabled = false;
      btn.textContent = t('ota.btnRetry');
    }
  });

  async function checkLastOtaResult() {
    try {
      const r = await api('/api/updater/last-result');
      if (!r || !r.present) return;
      if (r.ok && !r.rolledBack) {
        showToast(isRuUi()
          ? `✓ STRATUM успешно обновлён до v${r.version} по воздуху!`
          : `✓ STRATUM updated cleanly to v${r.version} over the air!`);
      } else if (r.rolledBack) {
        showToast(isRuUi()
          ? `⚠ Обновление v${r.version} откачено (файл был занят — закройте игру и повторите)`
          : `⚠ Update v${r.version} rolled back (file locked — close the game and retry)`);
      }
    } catch (_) {}
  }
  setTimeout(checkLastOtaResult, 900);

  // ---- v1.2.0: LIVE SIDEBAR SUMMARY, EDITABLE PATHS, STORAGE DRIVES & 3-STEP ONBOARDING WIZARD ----
  let storageDrivesCache = null;

  function formatGb(bytes) {
    const n = Number(bytes || 0);
    if (!n) return '—';
    const gb = n / (1024 * 1024 * 1024);
    if (gb >= 1000) return `${(gb / 1024).toFixed(1)} ${t('sidebar.hwTb') || 'TB'}`;
    return `${Math.round(gb)} ${t('sidebar.hwGb') || 'GB'}`;
  }

  function updateSidebarLiveSummary() {
    const curProf = (state.allProfiles || state.profiles || []).find(p => p.id === state.activeProfileId);
    const gEl = document.getElementById('slGameVal');
    const mEl = document.getElementById('slModsVal');
    const dEl = document.getElementById('slDiskVal');
    const nEl = document.getElementById('slNexusVal');

    if (gEl) {
      gEl.textContent = curProf ? (curProf.gameName || curProf.gameTag || curProf.name) : t('sidebar.noProfile');
    }
    if (mEl) {
      const cnt = state.lastActiveModsCount;
      mEl.textContent = (typeof cnt === 'number')
        ? t('sidebar.modsVal', { count: cnt })
        : '—';
    }
    if (dEl) {
      const pDir = (state.settings && state.settings.profilesDir) || (state.systemInfo && state.systemInfo.profilesDir) || '';
      const drv = (pDir && pDir.length >= 2 && pDir[1] === ':') ? pDir.slice(0, 2).toUpperCase() : '';
      const freeB = (storageDrivesCache && storageDrivesCache.profilesFreeBytes) || (state.systemInfo && state.systemInfo.profilesFreeBytes) || 0;
      dEl.textContent = freeB ? `${drv ? drv + ' ' : ''}${formatGb(freeB)}` : (drv || '—');
    }
    if (nEl) {
      if (state.nexusConnected) {
        nEl.textContent = state.nexusUsername || (state.nexusAuthMode === 'oauth' ? 'OAuth2 ✓' : 'API ✓');
        nEl.className = 'sl-v sl-ok';
      } else {
        nEl.textContent = t('sidebar.notConnected');
        nEl.className = 'sl-v sl-warn';
      }
    }
  }

  function renderDriveCardsInto(containerId, currentProfilesDir, onPickDrive) {
    const box = document.getElementById(containerId);
    if (!box || !storageDrivesCache || !Array.isArray(storageDrivesCache.drives)) return;
    const curDrv = (currentProfilesDir || '').slice(0, 2).toUpperCase();
    box.innerHTML = '';
    storageDrivesCache.drives.forEach(d => {
      const usedPct = d.totalBytes > 0 ? Math.min(100, Math.max(4, Math.round(((d.totalBytes - d.freeBytes) / d.totalBytes) * 100))) : 0;
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'drive-card' + (curDrv === d.letter.toUpperCase() ? ' active' : '');
      const pill = d.recommended
        ? `<span class="drive-rec-pill">★ ${escHtml(t('ob.recommended'))}</span>`
        : (d.isSystemDrive ? `<span class="drive-sys-pill">Windows</span>` : '');
      btn.innerHTML = `
        <div class="drive-card-top">
          <span class="drive-letter">💾 ${escHtml(d.letter)} ${d.label ? `<small style="font-weight:500;color:#94a3b8">${escHtml(d.label.slice(0, 12))}</small>` : ''}</span>
          ${pill}
        </div>
        <div class="drive-free">${escHtml(t('storage.freeOf', { free: formatGb(d.freeBytes), total: formatGb(d.totalBytes) }))}</div>
        <div class="drive-bar"><div class="drive-bar-fill" style="width:${usedPct}%"></div></div>
      `;
      btn.onclick = () => onPickDrive(d);
      box.appendChild(btn);
    });
  }

  async function loadStorageDrives() {
    try {
      const d = await api('/api/storage/drives');
      if (d && d.ok) {
        storageDrivesCache = d;
        renderDriveCardsInto('settingsDrivesGrid', state.settings.profilesDir || d.profilesDir, async (drv) => {
          await applyStoragePaths(drv.suggestedProfilesDir, drv.suggestedCasDir);
        });
        updateSidebarLiveSummary();
      }
    } catch (_) {}
  }

  async function applyStoragePaths(profilesDir, casCacheDir) {
    try {
      const r = await api('/api/storage/paths', {
        method: 'POST',
        body: JSON.stringify({ profilesDir: profilesDir || '', casCacheDir: casCacheDir || '' })
      });
      if (!r || !r.ok) {
        showToast(t('storage.toast.writeFail'));
        return false;
      }
      if (r.settings) state.settings = Object.assign(state.settings, r.settings);
      if (r.storage) storageDrivesCache = r.storage;
      syncSettingsUI();
      renderDriveCardsInto('settingsDrivesGrid', state.settings.profilesDir, async (drv) => {
        await applyStoragePaths(drv.suggestedProfilesDir, drv.suggestedCasDir);
      });
      await loadProfiles();
      updateSidebarLiveSummary();
      showToast(t('storage.toast.saved'));
      return true;
    } catch (_) {
      showToast(t('storage.toast.writeFail'));
      return false;
    }
  }

  async function pickAndSetActiveProfileGameDir() {
    const curProf = (state.allProfiles || state.profiles || []).find(p => p.id === state.activeProfileId);
    const title = curProf
      ? L(`Выбери папку игры ${curProf.gameName || ''} (где лежит .exe)`, `Select ${curProf.gameName || 'game'} folder (.exe)`)
      : L('Выбери папку игры (где лежит .exe)', 'Select game folder (.exe)');
    try {
      const picked = await api('/api/system/pick-folder', { method: 'POST', body: JSON.stringify({ title }) });
      if (!picked || !picked.ok || !picked.path) return;
      if (curProf && curProf.id) {
        const r = await api('/api/profiles/set-game-dir', {
          method: 'POST',
          body: JSON.stringify({ profileId: curProf.id, gameDir: picked.path })
        });
        if (r && r.ok) {
          showToast(t('storage.toast.gameDirUpdated', { ver: r.exeVersion || 'OK' }));
          await loadProfiles();
          await loadLayers(true);
          await refreshSettingsFromServer().catch(() => {});
          await loadEngines(false);
        } else {
          showToast(t('storage.toast.exeMissing', { exe: (r && r.expected) || '.exe' }));
        }
      }
    } catch (_) {
      showToast(t('storage.toast.exeMissing', { exe: '.exe' }));
    }
  }

  const btnPickProfDir = document.getElementById('btnPickProfilesDir');
  if (btnPickProfDir) {
    btnPickProfDir.onclick = async () => {
      const picked = await api('/api/system/pick-folder', {
        method: 'POST',
        body: JSON.stringify({ title: L('Выбери папку для хранения сборок и модов', 'Select folder for modpacks & profiles') })
      }).catch(() => null);
      if (picked && picked.ok && picked.path) await applyStoragePaths(picked.path, '');
    };
  }
  const btnPickCasDir = document.getElementById('btnPickCasDir');
  if (btnPickCasDir) {
    btnPickCasDir.onclick = async () => {
      const picked = await api('/api/system/pick-folder', {
        method: 'POST',
        body: JSON.stringify({ title: L('Выбери папку для кэша скачиваний (архивов)', 'Select folder for downloads cache') })
      }).catch(() => null);
      if (picked && picked.ok && picked.path) await applyStoragePaths('', picked.path);
    };
  }
  const btnPickActiveGame = document.getElementById('btnPickActiveGameDir');
  if (btnPickActiveGame) btnPickActiveGame.onclick = pickAndSetActiveProfileGameDir;
  const btnPlayerChangeGame = document.getElementById('playerChangeGameDirBtn');
  if (btnPlayerChangeGame) btnPlayerChangeGame.onclick = pickAndSetActiveProfileGameDir;

  const slDiskBtn = document.getElementById('slDiskBtn');
  if (slDiskBtn) slDiskBtn.onclick = () => openSettings('paths');
  const slNexusBtn = document.getElementById('slNexusBtn');
  if (slNexusBtn) slNexusBtn.onclick = () => switchView('nexus');
  const emptyGoNexus = document.getElementById('emptyGoNexus');
  if (emptyGoNexus) emptyGoNexus.onclick = () => switchView('nexus');
  const emptyGoImport = document.getElementById('emptyGoImport');
  if (emptyGoImport) emptyGoImport.onclick = () => switchView('engines');

  // ---- 3-STEP ONBOARDING WIZARD ----
  let obStep = 1;
  let obChosenMode = 'player';
  let obChosenAction = 'home';

  function renderOnboardingLangChips() {
    const row = document.getElementById('obLangRow');
    if (!row) return;
    row.innerHTML = '';
    const list = (i18n && i18n.catalog && i18n.catalog.length)
      ? i18n.catalog
      : [{ code: 'ru', nativeName: 'Русский' }, { code: 'en', nativeName: 'English' }];
    list.forEach(loc => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'ob-lang-chip' + (loc.code === (state.settings.language || i18n.currentCode) ? ' active' : '');
      btn.textContent = loc.nativeName || loc.name || loc.code;
      btn.onclick = async () => {
        await i18n.setLanguage(loc.code);
        state.settings.language = loc.code;
        renderOnboardingLangChips();
        renderOnboardingStep();
      };
      row.appendChild(btn);
    });
  }

  function renderOnboardingGames() {
    const list = document.getElementById('obGamesList');
    if (!list) return;
    const sorted = (state.engines || []).slice().sort((a, b) => {
      if (a.detected !== b.detected) return a.detected ? -1 : 1;
      if (a.isFlagship !== b.isFlagship) return a.isFlagship ? -1 : 1;
      return (a.displayName || '').localeCompare(b.displayName || '');
    });
    if (!sorted.length) {
      list.innerHTML = `<div class="loading-state">${escHtml(t('engines.scanning'))}</div>`;
      return;
    }
    list.innerHTML = '';
    sorted.forEach(g => {
      const row = document.createElement('div');
      row.className = 'ob-game-row' + (g.detected ? ' found' : '');
      const statusBadge = g.detected
        ? `<span class="engine-status found">✓ ${escHtml(g.storefront || 'PC')}${g.exeVersion ? ' • v' + escHtml(g.exeVersion) : ''}</span>`
        : `<span class="engine-status missing">${escHtml(t('engines.notDetected'))}</span>`;
      row.innerHTML = `
        <div class="ob-game-meta">
          <div class="ob-game-name">
            <span>${escHtml(g.displayName)}</span>
            ${statusBadge}
          </div>
          <div class="ob-game-path">${escHtml(g.detected && g.installDir ? g.installDir : L('Укажи папку, где лежит главный .exe', 'Point to the folder containing the game .exe'))}</div>
        </div>
        <button type="button" class="action-btn ${g.detected ? 'ghost' : 'cyan'} small">${escHtml(g.detected ? t('player.btnChangeGame') : t('ob.pickGameBtn'))}</button>
      `;
      row.querySelector('button').onclick = async () => {
        const picked = await api('/api/system/pick-folder', {
          method: 'POST',
          body: JSON.stringify({ title: L(`Выбери папку игры ${g.displayName} (где лежит .exe)`, `Select ${g.displayName} folder (.exe)`) })
        }).catch(() => null);
        if (!picked || !picked.ok || !picked.path) return;
        const r = await api('/api/games/set-path', {
          method: 'POST',
          body: JSON.stringify({ engineId: g.engineId, gameDir: picked.path })
        }).catch(() => null);
        if (r && r.ok) {
          showToast(L(`✓ ${g.displayName} (${r.exeVersion || 'OK'}) подключена!`, `✓ ${g.displayName} (${r.exeVersion || 'OK'}) linked!`));
          await loadEngines(false);
          renderOnboardingGames();
        } else {
          showToast(t('storage.toast.exeMissing', { exe: (r && r.expected) || '.exe' }));
        }
      };
      list.appendChild(row);
    });
  }

  function renderOnboardingStep() {
    const titles = {
      1: [t('ob.step1.title'), t('ob.step1.sub')],
      2: [t('ob.step2.title'), t('ob.step2.sub')],
      3: [t('ob.step3.title'), t('ob.step3.sub')]
    };
    const [tt, sb] = titles[obStep] || titles[1];
    const tEl = document.getElementById('obStepTitle');
    const sEl = document.getElementById('obStepSub');
    if (tEl) tEl.textContent = tt;
    if (sEl) sEl.textContent = sb;
    [1, 2, 3].forEach(n => {
      const pane = document.getElementById(`obPane${n}`);
      if (pane) pane.classList.toggle('active', n === obStep);
      const dot = document.querySelector(`.ob-dot[data-ob-dot="${n}"]`);
      if (dot) {
        dot.classList.toggle('active', n === obStep);
        dot.classList.toggle('done', n < obStep);
      }
    });
    document.getElementById('obBackBtn')?.classList.toggle('hidden', obStep === 1);
    document.getElementById('obNextBtn')?.classList.toggle('hidden', obStep === 3);
    document.getElementById('obFinishBtn')?.classList.toggle('hidden', obStep !== 3);
    if (obStep === 2) renderOnboardingGames();
  }

  async function openOnboardingWizard(startStep = 1) {
    if (state.settingsOpen) closeSettings();
    obStep = startStep;
    obChosenMode = state.settings.defaultMode || 'player';
    obChosenAction = 'home';

    await loadStorageDrives();
    if (!state.engines || !state.engines.length) await loadEngines(false);

    const profInp = document.getElementById('obProfilesInput');
    const casInp  = document.getElementById('obCasInput');
    // For fresh onboarding on C: when a larger non-system drive exists, pre-suggest the recommended drive!
    let sugProf = state.settings.profilesDir || (storageDrivesCache && storageDrivesCache.profilesDir) || '';
    let sugCas  = state.settings.casCacheDir || (storageDrivesCache && storageDrivesCache.casCacheDir) || '';
    if (!state.settings.onboardingDone && storageDrivesCache && Array.isArray(storageDrivesCache.drives)) {
      const rec = storageDrivesCache.drives.find(d => d.recommended);
      const curIsSys = storageDrivesCache.drives.some(d => d.isSystemDrive && sugProf.toUpperCase().startsWith(d.letter.toUpperCase()));
      if (rec && curIsSys && !rec.isSystemDrive) {
        sugProf = rec.suggestedProfilesDir;
        sugCas  = rec.suggestedCasDir;
      }
    }
    if (profInp) profInp.value = sugProf;
    if (casInp)  casInp.value  = sugCas;

    renderOnboardingLangChips();
    const onObDrivePick = (drv) => {
      if (profInp) profInp.value = drv.suggestedProfilesDir;
      if (casInp)  casInp.value  = drv.suggestedCasDir;
      renderDriveCardsInto('obDrivesGrid', drv.suggestedProfilesDir, onObDrivePick);
    };
    renderDriveCardsInto('obDrivesGrid', sugProf, onObDrivePick);
    document.querySelectorAll('.ob-mode-card').forEach(b => b.classList.toggle('active', b.dataset.obMode === obChosenMode));
    document.querySelectorAll('.ob-start-btn').forEach(b => b.classList.toggle('active', b.dataset.obAction === obChosenAction));

    renderOnboardingStep();
    const st = document.getElementById('onboardingStage');
    if (st) { st.classList.add('open'); st.setAttribute('aria-hidden', 'false'); }
  }

  function closeOnboardingWizard() {
    const st = document.getElementById('onboardingStage');
    if (st) { st.classList.remove('open'); st.setAttribute('aria-hidden', 'true'); }
  }

  async function finishOnboarding(skipOnly = false) {
    const payload = skipOnly
      ? { onboardingDone: true }
      : {
          language: state.settings.language || 'ru',
          profilesDir: (document.getElementById('obProfilesInput')?.value || '').trim(),
          casCacheDir: (document.getElementById('obCasInput')?.value || '').trim(),
          defaultMode: obChosenMode,
          onboardingDone: true
        };
    try {
      const r = await api('/api/onboarding/complete', { method: 'POST', body: JSON.stringify(payload) });
      if (!r || !r.ok) {
        showToast(t('storage.toast.writeFail'));
        return;
      }
      if (r.settings) state.settings = Object.assign(state.settings, r.settings);
      if (r.storage) storageDrivesCache = r.storage;
      closeOnboardingWizard();
      state.mode = state.settings.defaultMode === 'architect' ? 'architect' : 'player';
      applyUxModeBodyClass();
      syncSettingsUI();
      await loadProfiles();
      if (!skipOnly) {
        if (obChosenAction === 'nexus') switchView('nexus');
        else if (obChosenAction === 'engines') switchView('engines');
        else switchView(state.mode);
        showToast(t('ob.toastDone'));
      }
    } catch (_) {
      showToast(t('storage.toast.writeFail'));
    }
  }

  document.getElementById('obPickProfilesBtn')?.addEventListener('click', async () => {
    const picked = await api('/api/system/pick-folder', {
      method: 'POST',
      body: JSON.stringify({ title: L('Выбери папку для хранения сборок и модов', 'Select folder for modpacks & profiles') })
    }).catch(() => null);
    if (picked && picked.ok && picked.path) {
      const inp = document.getElementById('obProfilesInput');
      if (inp) inp.value = picked.path;
    }
  });
  document.getElementById('obPickCasBtn')?.addEventListener('click', async () => {
    const picked = await api('/api/system/pick-folder', {
      method: 'POST',
      body: JSON.stringify({ title: L('Выбери папку для кэша скачиваний', 'Select folder for downloads cache') })
    }).catch(() => null);
    if (picked && picked.ok && picked.path) {
      const inp = document.getElementById('obCasInput');
      if (inp) inp.value = picked.path;
    }
  });
  document.querySelectorAll('.ob-mode-card').forEach(btn => {
    btn.onclick = () => {
      obChosenMode = btn.dataset.obMode || 'player';
      document.querySelectorAll('.ob-mode-card').forEach(b => b.classList.toggle('active', b === btn));
    };
  });
  document.querySelectorAll('.ob-start-btn').forEach(btn => {
    btn.onclick = () => {
      obChosenAction = btn.dataset.obAction || 'home';
      document.querySelectorAll('.ob-start-btn').forEach(b => b.classList.toggle('active', b === btn));
    };
  });
  document.getElementById('obNextBtn')?.addEventListener('click', () => { if (obStep < 3) { obStep++; renderOnboardingStep(); } });
  document.getElementById('obBackBtn')?.addEventListener('click', () => { if (obStep > 1) { obStep--; renderOnboardingStep(); } });
  document.getElementById('obFinishBtn')?.addEventListener('click', () => finishOnboarding(false));
  document.getElementById('obSkipBtn')?.addEventListener('click', () => finishOnboarding(true));
  document.getElementById('btnSidebarWizard')?.addEventListener('click', () => openOnboardingWizard(1));
  document.getElementById('btnOpenOnboardingFromSettings')?.addEventListener('click', () => openOnboardingWizard(1));
  document.getElementById('emptyGoWizard')?.addEventListener('click', () => openOnboardingWizard(1));

  // ============================================================================
  // STRATUM v1.6.0-beta — TACTILE PROCEDURAL UI ENGINE
  // Material Switcher • Per-Game Themes • Collapsible 3D VFS Drawer •
  // Offline Procedural Hero Canvas • Custom Screenshot Cover • 1-Click Pack Deck
  // ============================================================================
  const GAME_THEMES = {
    skyrimse: { cls: 'theme-skyrim', art: 'aurora', pal: ['#0a1426', '#38f2c2', '#8b5cf6'] },
    skyrimvr: { cls: 'theme-skyrim', art: 'aurora', pal: ['#0a1426', '#38f2c2', '#8b5cf6'] },
    oblivionremastered: { cls: 'theme-skyrim', art: 'aurora', pal: ['#0f1428', '#38bdf8', '#a78bfa'] },
    morrowind: { cls: 'theme-skyrim', art: 'aurora', pal: ['#0e1524', '#38f2c2', '#f59e0b'] },
    cyberpunk2077: { cls: 'theme-cyberpunk', art: 'cyber', pal: ['#190b1f', '#fcee0a', '#ff2a85'] },
    stalker2: { cls: 'theme-stalker', art: 'fo4_radar', pal: ['#1a120a', '#fb923c', '#84cc16'] },
    falloutnv: { cls: 'theme-stalker', art: 'fo4_radar', pal: ['#1a130b', '#fb923c', '#f59e0b'] },
    fallout3: { cls: 'theme-stalker', art: 'fo4_radar', pal: ['#101812', '#84cc16', '#fb923c'] },
    bg3: { cls: 'theme-bg3', art: 'aurora', pal: ['#1c0e13', '#e8b959', '#f43f5e'] },
    baldursgate3: { cls: 'theme-bg3', art: 'aurora', pal: ['#1c0e13', '#e8b959', '#f43f5e'] },
    witcher3: { cls: 'theme-bg3', art: 'aurora', pal: ['#1a1014', '#e8b959', '#ef4444'] },
    eldenring: { cls: 'theme-bg3', art: 'aurora', pal: ['#19140b', '#e8b959', '#d97706'] },
    kcd2: { cls: 'theme-bg3', art: 'aurora', pal: ['#1a120e', '#e8b959', '#b91c1c'] },
    bannerlord: { cls: 'theme-bannerlord', art: 'bannerlord', pal: ['#18120c', '#f59e0b', '#38bdf8'] }
  };
  const DEFAULT_GAME_THEME = { cls: '', art: 'fo4_radar', pal: ['#091628', '#00e5ff', '#f59e0b'] };

  let activeHeroTheme = DEFAULT_GAME_THEME;
  let heroRafId = 0;
  let heroCw = 0, heroCh = 0;
  let heroMouseX = 0.72, heroMouseY = 0.35;
  let heroTick = 0;
  let heroLines = [];
  let heroParticles = [];

  function resolveGameTheme(engineId) {
    const key = String(engineId || '').toLowerCase();
    if (GAME_THEMES[key]) return GAME_THEMES[key];
    if (key.includes('skyrim') || key.includes('oblivion')) return GAME_THEMES.skyrimse;
    if (key.includes('cyberpunk')) return GAME_THEMES.cyberpunk2077;
    if (key.includes('stalker')) return GAME_THEMES.stalker2;
    if (key.includes('bannerlord') || key.includes('mountandblade')) return GAME_THEMES.bannerlord;
    if (key.includes('bg3') || key.includes('baldur') || key.includes('witcher') || key.includes('elden')) return GAME_THEMES.bg3;
    return DEFAULT_GAME_THEME;
  }

  function applyGameTheme(engineId) {
    const theme = resolveGameTheme(engineId);
    activeHeroTheme = theme;
    document.body.classList.remove('theme-skyrim', 'theme-cyberpunk', 'theme-stalker', 'theme-bg3', 'theme-bannerlord');
    if (theme.cls) document.body.classList.add(theme.cls);
  }

  function setUiMaterial(mat, silent) {
    const safeMat = (mat === 'titanium' || mat === 'slate') ? mat : 'carbon';
    document.body.classList.remove('mat-carbon', 'mat-titanium', 'mat-slate');
    document.body.classList.add('mat-' + safeMat);
    document.querySelectorAll('#matSwitcher .mat-btn').forEach(b => {
      b.classList.toggle('active', b.dataset.mat === safeMat);
    });
    try { localStorage.setItem('stratum_ui_material', safeMat); } catch (_) {}
    if (!silent) {
      const lbl = t('mat.' + safeMat);
      showToast(t('mat.toast', { name: lbl }));
    }
  }

  function setRightDrawerCollapsed(collapsed, silent) {
    const isCol = Boolean(collapsed);
    document.body.classList.toggle('right-collapsed', isCol);
    const btnTop = document.getElementById('btnToggleRightDrawer');
    if (btnTop) btnTop.classList.toggle('active-toggle', !isCol);
    try { localStorage.setItem('stratum_right_collapsed', isCol ? '1' : '0'); } catch (_) {}
    setTimeout(() => {
      if (typeof resizeHeroCanvas === 'function') resizeHeroCanvas();
    }, 360);
    if (!silent) {
      showToast(isCol ? t('drawer.toastHidden') : t('drawer.toastShown'));
    }
  }

  function coverStorageKey(profileId) {
    return 'stratum_cover_' + String(profileId || '');
  }

  function getStoredCover(profileId) {
    if (!profileId) return '';
    try { return localStorage.getItem(coverStorageKey(profileId)) || ''; } catch (_) { return ''; }
  }

  function syncHeroCoverForActiveProfile() {
    const img = document.getElementById('heroCoverImg');
    const clrBtn = document.getElementById('btnHeroCoverClear');
    if (!img) return;
    const dataUrl = getStoredCover(state.activeProfileId);
    if (dataUrl) {
      img.onload = () => img.classList.add('loaded');
      img.onerror = () => img.classList.remove('loaded');
      img.src = dataUrl;
      if (img.complete && img.naturalWidth > 0) img.classList.add('loaded');
      if (clrBtn) clrBtn.classList.remove('hidden');
    } else {
      img.classList.remove('loaded');
      img.removeAttribute('src');
      if (clrBtn) clrBtn.classList.add('hidden');
    }
  }

  function handleHeroCoverFile(file) {
    if (!file || !state.activeProfileId) return;
    const reader = new FileReader();
    reader.onload = () => {
      const tmp = new Image();
      tmp.onload = () => {
        const maxW = 1280;
        const scale = tmp.width > maxW ? (maxW / tmp.width) : 1;
        const w = Math.max(1, Math.round(tmp.width * scale));
        const h = Math.max(1, Math.round(tmp.height * scale));
        const cv = document.createElement('canvas');
        cv.width = w;
        cv.height = h;
        const c2 = cv.getContext('2d');
        if (c2) c2.drawImage(tmp, 0, 0, w, h);
        let compressed = '';
        try { compressed = cv.toDataURL('image/jpeg', 0.82); } catch (_) { compressed = String(reader.result || ''); }
        try {
          localStorage.setItem(coverStorageKey(state.activeProfileId), compressed);
          syncHeroCoverForActiveProfile();
          renderPlayerPacksDeck();
          showToast(t('hero.coverSaved'));
        } catch (_) {
          showToast(t('hero.coverTooBig'));
        }
      };
      tmp.src = String(reader.result || '');
    };
    reader.readAsDataURL(file);
  }

  function resizeHeroCanvas() {
    const cv = document.getElementById('heroCanvas');
    const card = document.getElementById('heroCard');
    if (!cv || !card) return;
    const rect = card.getBoundingClientRect();
    if (rect.width < 10 || rect.height < 10) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    heroCw = Math.max(rect.width, 300);
    heroCh = Math.max(rect.height, 200);
    cv.width = Math.floor(heroCw * dpr);
    cv.height = Math.floor(heroCh * dpr);
    const ctx = cv.getContext('2d');
    if (ctx) ctx.setTransform(dpr, 0, 0, dpr, 0, 0);

    heroLines = [];
    for (let i = 0; i < 90; i++) {
      heroLines.push({
        x: Math.random() * heroCw,
        y: Math.random() * heroCh,
        len: 50 + Math.random() * 210,
        alpha: 0.015 + Math.random() * 0.04,
        bright: Math.random() > 0.35
      });
    }
    heroParticles = [];
    for (let i = 0; i < 28; i++) {
      heroParticles.push({
        x: Math.random() * heroCw,
        y: Math.random() * heroCh,
        r: 0.9 + Math.random() * 1.9,
        vx: (Math.random() - 0.35) * 0.34,
        vy: -0.14 - Math.random() * 0.36,
        phase: Math.random() * Math.PI * 2,
        warm: Math.random() > 0.55
      });
    }
  }

  function drawHeroCanvasFrame() {
    heroRafId = 0;
    if (state.view !== 'player' || document.hidden || document.body.classList.contains('game-running')) return;
    const cv = document.getElementById('heroCanvas');
    if (!cv) return;
    if (heroCw < 10 || heroCh < 10) resizeHeroCanvas();
    const ctx = cv.getContext('2d');
    if (!ctx || heroCw < 10) return;

    heroTick += 0.014;
    const style = activeHeroTheme.art || 'fo4_radar';
    const [cBg, cPrimary, cSecondary] = activeHeroTheme.pal || DEFAULT_GAME_THEME.pal;

    const baseGrad = ctx.createLinearGradient(0, 0, heroCw, heroCh);
    baseGrad.addColorStop(0, '#070b14');
    baseGrad.addColorStop(0.55, cBg);
    baseGrad.addColorStop(1, '#080e1a');
    ctx.fillStyle = baseGrad;
    ctx.fillRect(0, 0, heroCw, heroCh);

    for (let i = 0; i < heroLines.length; i++) {
      const l = heroLines[i];
      ctx.strokeStyle = l.bright ? `rgba(210, 235, 255, ${l.alpha})` : `rgba(0, 0, 0, ${l.alpha * 2.2})`;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(l.x, l.y);
      ctx.lineTo(l.x + l.len, l.y + (style === 'aurora' ? 2.5 : 0));
      ctx.stroke();
    }

    if (style === 'fo4_radar') {
      ctx.save();
      const rx = heroCw * 0.80, ry = heroCh * 0.46;
      for (let r = 42; r <= 185; r += 38) {
        ctx.beginPath();
        ctx.arc(rx, ry, r, 0, Math.PI * 2);
        ctx.strokeStyle = r === 118 ? 'rgba(0, 229, 255, 0.24)' : 'rgba(255, 255, 255, 0.065)';
        ctx.setLineDash(r % 76 === 0 ? [7, 5] : []);
        ctx.stroke();
      }
      ctx.setLineDash([]);
      const sweep = heroTick * 0.65;
      const radGrad = ctx.createRadialGradient(rx, ry, 8, rx, ry, 180);
      radGrad.addColorStop(0, 'rgba(0, 229, 255, 0.22)');
      radGrad.addColorStop(1, 'transparent');
      ctx.fillStyle = radGrad;
      ctx.beginPath();
      ctx.moveTo(rx, ry);
      ctx.arc(rx, ry, 180, sweep, sweep + 0.72);
      ctx.closePath();
      ctx.fill();
      ctx.restore();
    } else if (style === 'cyber') {
      ctx.save();
      ctx.strokeStyle = 'rgba(255, 42, 133, 0.14)';
      ctx.lineWidth = 1;
      for (let gx = heroCw * 0.48; gx < heroCw; gx += 34) {
        ctx.beginPath(); ctx.moveTo(gx, 0); ctx.lineTo(gx - 38, heroCh); ctx.stroke();
      }
      const neon = ctx.createRadialGradient(heroCw * 0.82, heroCh * 0.35, 10, heroCw * 0.82, heroCh * 0.35, 230);
      neon.addColorStop(0, 'rgba(252, 238, 10, 0.18)');
      neon.addColorStop(0.5, 'rgba(255, 42, 133, 0.13)');
      neon.addColorStop(1, 'transparent');
      ctx.fillStyle = neon;
      ctx.fillRect(0, 0, heroCw, heroCh);
      ctx.restore();
    } else if (style === 'bannerlord') {
      ctx.save();
      const sun = ctx.createRadialGradient(heroCw * 0.82, heroCh * 0.28, 12, heroCw * 0.82, heroCh * 0.28, 250);
      sun.addColorStop(0, 'rgba(245, 158, 11, 0.22)');
      sun.addColorStop(0.55, 'rgba(56, 189, 248, 0.10)');
      sun.addColorStop(1, 'transparent');
      ctx.fillStyle = sun;
      ctx.fillRect(0, 0, heroCw, heroCh);
      ctx.strokeStyle = 'rgba(251, 191, 36, 0.08)';
      ctx.lineWidth = 1.2;
      for (let k = 0; k < 5; k++) {
        ctx.beginPath();
        ctx.moveTo(heroCw * (0.55 + k * 0.1), 0);
        ctx.lineTo(heroCw * (0.42 + k * 0.12), heroCh);
        ctx.stroke();
      }
      ctx.restore();
    } else {
      ctx.save();
      for (let b = 0; b < 3; b++) {
        ctx.beginPath();
        const baseY = heroCh * (0.28 + b * 0.16);
        ctx.moveTo(0, baseY);
        for (let x = 0; x <= heroCw; x += 30) {
          const wave = Math.sin(x * 0.008 + heroTick * (1.05 + b * 0.28) + b) * 24;
          ctx.lineTo(x, baseY + wave);
        }
        ctx.lineTo(heroCw, heroCh); ctx.lineTo(0, heroCh); ctx.closePath();
        const aurGrad = ctx.createLinearGradient(0, baseY - 30, 0, baseY + 90);
        aurGrad.addColorStop(0, cPrimary + '30');
        aurGrad.addColorStop(1, 'transparent');
        ctx.fillStyle = aurGrad;
        ctx.fill();
      }
      ctx.restore();
    }

    const lx = heroMouseX * heroCw;
    const ly = heroMouseY * heroCh;
    const spot = ctx.createRadialGradient(lx, ly, 8, lx, ly, 240);
    spot.addColorStop(0, 'rgba(255, 255, 255, 0.10)');
    spot.addColorStop(0.5, 'rgba(255, 255, 255, 0.025)');
    spot.addColorStop(1, 'transparent');
    ctx.fillStyle = spot;
    ctx.fillRect(0, 0, heroCw, heroCh);

    for (let i = 0; i < heroParticles.length; i++) {
      const p = heroParticles[i];
      p.x += p.vx;
      p.y += (style === 'aurora') ? Math.abs(p.vy) * 0.7 : p.vy;
      if (p.y < -6) { p.y = heroCh + 6; p.x = Math.random() * heroCw; }
      if (p.y > heroCh + 6) { p.y = -6; p.x = Math.random() * heroCw; }
      if (p.x < -6) p.x = heroCw + 6;
      if (p.x > heroCw + 6) p.x = -6;
      const tw = 0.35 + 0.55 * Math.abs(Math.sin(heroTick * 2 + p.phase));
      ctx.fillStyle = p.warm ? cSecondary : cPrimary;
      ctx.globalAlpha = tw * 0.65;
      ctx.beginPath();
      ctx.arc(p.x, p.y, p.r, 0, Math.PI * 2);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
    heroRafId = requestAnimationFrame(drawHeroCanvasFrame);
  }

  function syncHeroCanvasLoop() {
    const shouldRun = (state.view === 'player' && !document.hidden && !document.body.classList.contains('game-running'));
    if (shouldRun) {
      resizeHeroCanvas();
      if (!heroRafId) heroRafId = requestAnimationFrame(drawHeroCanvasFrame);
    } else if (heroRafId) {
      cancelAnimationFrame(heroRafId);
      heroRafId = 0;
    }
  }

  function renderPlayerPacksDeck() {
    const deck = document.getElementById('playerPacksDeck');
    const heading = document.getElementById('playerPacksHeading');
    if (!deck) return;
    const list = state.allProfiles && state.allProfiles.length ? state.allProfiles : (state.profiles || []);
    if (heading) heading.textContent = t('deck.titleCount', { count: list.length });

    const tiles = list.map(p => {
      const isAct = (p.id === state.activeProfileId);
      const label = profLabel(p);
      const th = resolveGameTheme(p.engineId);
      const grad = `linear-gradient(135deg, ${th.pal[0]}, ${th.pal[1]}44, ${th.pal[2]}33)`;
      const cover = getStoredCover(p.id);
      const imgHtml = cover ? `<img src="${cover}" alt="" />` : '';
      const activeBadge = isAct ? `<span class="col-active-pill">${escHtml(t('deck.active'))}</span>` : '';
      return `
        <button class="col-tile sheen-surface ${isAct ? 'active' : ''}" data-deck-prof="${escHtml(p.id)}">
          <div class="col-thumb" style="background: ${grad};">
            ${imgHtml}
            <span class="col-origin">${escHtml(p.gameTag || 'VFS')}</span>
            ${activeBadge}
          </div>
          <div class="col-info">
            <div class="col-name" title="${escHtml(label)}">${escHtml(label)}</div>
            <div class="col-meta">
              <span>${escHtml(p.gameName || p.engineId || 'STRATUM')}</span>
              <span>${p.isRunning ? '● LIVE' : ''}</span>
            </div>
          </div>
        </button>
      `;
    }).join('');

    const addForgeTile = `
      <button class="col-tile col-tile-add sheen-surface" id="deckNewPackTile">
        <div class="col-add-plus">✨</div>
        <div class="col-name">${escHtml(t('deck.newPackTitle'))}</div>
        <div class="col-meta" style="justify-content:center">${escHtml(t('deck.newPackSub'))}</div>
      </button>
    `;
    const goNexusTile = `
      <button class="col-tile col-tile-add sheen-surface" id="deckGoNexusTile">
        <div class="col-add-plus">🌐</div>
        <div class="col-name">${escHtml(t('deck.nexusTitle'))}</div>
        <div class="col-meta" style="justify-content:center">${escHtml(t('deck.nexusSub'))}</div>
      </button>
    `;

    deck.innerHTML = tiles + addForgeTile + goNexusTile;
    deck.querySelectorAll('[data-deck-prof]').forEach(btn => {
      btn.onclick = () => {
        const pid = btn.getAttribute('data-deck-prof');
        if (pid && pid !== state.activeProfileId) switchToProfile(pid, false);
      };
    });
    const bNew = document.getElementById('deckNewPackTile');
    const bNex = document.getElementById('deckGoNexusTile');
    if (bNew) bNew.onclick = () => openForgeModal();
    if (bNex) bNex.onclick = () => switchView('nexus');
  }

  function initTactileUi() {
    // 1. Restore saved chassis texture material
    let savedMat = 'carbon';
    try { savedMat = localStorage.getItem('stratum_ui_material') || 'carbon'; } catch (_) {}
    setUiMaterial(savedMat, true);

    document.querySelectorAll('#matSwitcher .mat-btn').forEach(btn => {
      btn.addEventListener('click', () => setUiMaterial(btn.dataset.mat, false));
    });

    // 2. Restore & bind Collapsible 3D VFS Right Panel
    let savedCollapsed = false;
    try { savedCollapsed = localStorage.getItem('stratum_right_collapsed') === '1'; } catch (_) {}
    setRightDrawerCollapsed(savedCollapsed, true);

    const toggleDrawer = () => setRightDrawerCollapsed(!document.body.classList.contains('right-collapsed'), false);
    document.getElementById('btnToggleRightDrawer')?.addEventListener('click', toggleDrawer);
    document.getElementById('btnCollapseRightPanel')?.addEventListener('click', () => setRightDrawerCollapsed(true, false));

    // 3. Home Hero Quick Dock buttons (Forge / Tools / Tweaks / Body Studio) + Custom Cover Upload
    document.getElementById('playerForgeNewBtn')?.addEventListener('click', () => openForgeModal());
    document.getElementById('playerToolsBtn')?.addEventListener('click', () => openToolsModal());
    document.getElementById('playerTweakBtn')?.addEventListener('click', () => openTweakModal());
    document.getElementById('playerBodyStudioBtn')?.addEventListener('click', () => openBodyStudioModal());
    document.getElementById('archBodyStudioBtn')?.addEventListener('click', () => openBodyStudioModal());

    const coverInp = document.getElementById('heroCoverInput');
    document.getElementById('btnHeroCoverUpload')?.addEventListener('click', () => { if (coverInp) coverInp.click(); });
    if (coverInp) {
      coverInp.addEventListener('change', (ev) => {
        const f = ev.target.files && ev.target.files[0];
        if (f) handleHeroCoverFile(f);
        ev.target.value = '';
      });
    }
    document.getElementById('btnHeroCoverClear')?.addEventListener('click', () => {
      if (!state.activeProfileId) return;
      try { localStorage.removeItem(coverStorageKey(state.activeProfileId)); } catch (_) {}
      syncHeroCoverForActiveProfile();
      renderPlayerPacksDeck();
      showToast(t('hero.coverCleared'));
    });

    // 4. O(1) Throttled Specular Cursor Sheen (Zero layout thrashing)
    let sheenRaf = 0;
    let lastEv = null;
    document.addEventListener('pointermove', (ev) => {
      lastEv = ev;
      if (sheenRaf) return;
      sheenRaf = requestAnimationFrame(() => {
        sheenRaf = 0;
        if (!lastEv || !lastEv.target || typeof lastEv.target.closest !== 'function') return;
        const surf = lastEv.target.closest('.sheen-surface');
        if (!surf) return;
        const rect = surf.getBoundingClientRect();
        const x = lastEv.clientX - rect.left;
        const y = lastEv.clientY - rect.top;
        surf.style.setProperty('--mx', x + 'px');
        surf.style.setProperty('--my', y + 'px');
        if (surf.id === 'heroCard' && rect.width > 0 && rect.height > 0) {
          heroMouseX = x / rect.width;
          heroMouseY = y / rect.height;
        }
      });
    }, { passive: true });

    window.addEventListener('resize', () => {
      if (state.view === 'player') resizeHeroCanvas();
    });
    document.addEventListener('visibilitychange', syncHeroCanvasLoop);
  }

  // ==================== V1.7.0 "BODY STUDIO" (NATIVE BODYSLIDE VFS BRIDGE) ====================
  const bsState = {
    data: null,
    selectedPreset: '',
    selectedPresetXml: '',
    selectedOutfits: new Set(),
    presetFilter: 'all',
    presetQuery: '',
    outfitQuery: '',
    groupFilter: '',
    pollTimer: null,
    building: false,
  };

  function bsT(key, fallback) {
    const v = t(key);
    return (v && v !== key) ? v : fallback;
  }

  function formatBytesCompactBs(bytes) {
    const n = Number(bytes || 0);
    if (n >= 1024 * 1024 * 1024) return (n / (1024 * 1024 * 1024)).toFixed(2) + ' GB';
    if (n >= 1024 * 1024) return (n / (1024 * 1024)).toFixed(1) + ' MB';
    if (n >= 1024) return (n / 1024).toFixed(0) + ' KB';
    return n + ' B';
  }

  function updateBsBuildButton() {
    const btn = document.getElementById('bsBuildBtn');
    const cntChip = document.getElementById('bsOutfitSelectedCount');
    const total = (bsState.data && Array.isArray(bsState.data.outfits)) ? bsState.data.outfits.length : 0;
    const sel = bsState.selectedOutfits.size;
    if (cntChip) cntChip.textContent = `${sel} / ${total}`;
    if (!btn) return;
    const base = bsT('bodyStudio.btn.build', '⚡ Собрать в слой VFS');
    btn.textContent = sel > 0 ? `${base} (${sel})` : base;
    const ready = !!(bsState.data && bsState.data.supported && bsState.data.bodySlideFound &&
                     bsState.selectedPreset && sel > 0 && !bsState.building);
    btn.disabled = !ready;
  }

  function renderBsPresets() {
    const list = document.getElementById('bsPresetList');
    const cnt = document.getElementById('bsPresetCount');
    if (!list) return;
    const all = (bsState.data && Array.isArray(bsState.data.presets)) ? bsState.data.presets : [];
    const q = (bsState.presetQuery || '').trim().toLowerCase();
    const flt = bsState.presetFilter || 'all';
    const filtered = all.filter(p => {
      if (flt === 'zeroed' && !p.isZeroed) return false;
      if (flt !== 'all' && flt !== 'zeroed' && p.family !== flt) return false;
      if (q && !(p.name || '').toLowerCase().includes(q) && !(p.modName || '').toLowerCase().includes(q)) return false;
      return true;
    });
    if (cnt) cnt.textContent = `${filtered.length}`;
    if (!filtered.length) {
      list.innerHTML = `<div class="loading-state">${escHtml(all.length ? 'Пресеты по фильтру не найдены' : 'Пресеты SliderPresets не найдены в активных модах')}</div>`;
      return;
    }
    const lblBust  = escHtml(bsT('bodyStudio.stat.bust', 'Грудь'));
    const lblWaist = escHtml(bsT('bodyStudio.stat.waist', 'Талия'));
    const lblHips  = escHtml(bsT('bodyStudio.stat.hips', 'Бёдра'));
    list.innerHTML = filtered.map(p => {
      const sel = (bsState.selectedPreset === p.name) ? ' selected' : '';
      const zeroBadge = p.isZeroed ? '<span class="bs-badge zeroed">★ Zeroed</span>' : '';
      const famBadge = p.family ? `<span class="bs-badge">${escHtml(p.family)}</span>` : '';
      return `<div class="bs-preset-card${sel}" data-bs-preset="${escHtml(p.name)}" data-bs-xml="${escHtml(p.xmlPath || '')}">
        <div class="bs-preset-top">
          <span class="bs-preset-name">${escHtml(p.name)}</span>
          <div class="bs-preset-badges">${zeroBadge}${famBadge}</div>
        </div>
        <div class="bs-preset-mod">${escHtml(p.modName || '')}${p.baseSet ? ' • ' + escHtml(p.baseSet) : ''}</div>
        <div class="bs-bars">
          <div class="bs-bar-item">
            <div class="bs-bar-lbl"><span>${lblBust}</span><span>${p.bust || 50}%</span></div>
            <div class="bs-bar-track"><div class="bs-bar-fill bust" style="width:${p.bust || 50}%"></div></div>
          </div>
          <div class="bs-bar-item">
            <div class="bs-bar-lbl"><span>${lblWaist}</span><span>${p.waist || 50}%</span></div>
            <div class="bs-bar-track"><div class="bs-bar-fill waist" style="width:${p.waist || 50}%"></div></div>
          </div>
          <div class="bs-bar-item">
            <div class="bs-bar-lbl"><span>${lblHips}</span><span>${p.hips || 50}%</span></div>
            <div class="bs-bar-track"><div class="bs-bar-fill hips" style="width:${p.hips || 50}%"></div></div>
          </div>
        </div>
      </div>`;
    }).join('');
    list.querySelectorAll('.bs-preset-card').forEach(el => {
      el.onclick = () => {
        bsState.selectedPreset = el.getAttribute('data-bs-preset') || '';
        bsState.selectedPresetXml = el.getAttribute('data-bs-xml') || '';
        renderBsPresets();
        updateBsBuildButton();
      };
    });
  }

  function getFilteredBsOutfits() {
    const all = (bsState.data && Array.isArray(bsState.data.outfits)) ? bsState.data.outfits : [];
    const q = (bsState.outfitQuery || '').trim().toLowerCase();
    const grp = bsState.groupFilter || '';
    return all.filter(o => {
      if (grp && !(Array.isArray(o.groups) && o.groups.includes(grp))) return false;
      if (q && !(o.name || '').toLowerCase().includes(q) && !(o.modName || '').toLowerCase().includes(q)) return false;
      return true;
    });
  }

  function renderBsOutfits() {
    const list = document.getElementById('bsOutfitList');
    if (!list) return;
    const filtered = getFilteredBsOutfits();
    if (!filtered.length) {
      const hasAny = bsState.data && Array.isArray(bsState.data.outfits) && bsState.data.outfits.length > 0;
      list.innerHTML = `<div class="loading-state">${escHtml(hasAny ? 'По фильтру ничего не найдено' : 'Сеты SliderSets (.osp) не найдены в активных модах')}</div>`;
      updateBsBuildButton();
      return;
    }
    const bodyTag = escHtml(bsT('bodyStudio.tag.body', 'ТЕЛО'));
    list.innerHTML = filtered.map(o => {
      const checked = bsState.selectedOutfits.has(o.name);
      const bTag = o.isBody ? `<span class="bs-badge body-tag">${bodyTag}</span>` : '';
      const subParts = [o.modName || ''];
      if (o.outputFile) subParts.push(o.outputFile);
      return `<label class="bs-outfit-row${checked ? ' checked' : ''}" data-bs-outfit="${escHtml(o.name)}">
        <input type="checkbox" ${checked ? 'checked' : ''} />
        <div class="bs-outfit-info">
          <div class="bs-outfit-name">${bTag}<span>${escHtml(o.name)}</span></div>
          <div class="bs-outfit-sub">${escHtml(subParts.filter(Boolean).join(' • '))}</div>
        </div>
      </label>`;
    }).join('');
    list.querySelectorAll('.bs-outfit-row').forEach(row => {
      const cb = row.querySelector('input[type="checkbox"]');
      const name = row.getAttribute('data-bs-outfit') || '';
      if (!cb) return;
      cb.onchange = () => {
        if (cb.checked) bsState.selectedOutfits.add(name);
        else bsState.selectedOutfits.delete(name);
        row.classList.toggle('checked', cb.checked);
        updateBsBuildButton();
      };
    });
    updateBsBuildButton();
  }

  function renderBsInspection(d) {
    bsState.data = d;
    const exeBadge = document.getElementById('bsExeBadge');
    const srcBadge = document.getElementById('bsSourcesBadge');
    const outBadge = document.getElementById('bsOutputBadge');
    const clearBtn = document.getElementById('bsClearBtn');
    const openGuiBtn = document.getElementById('bsOpenGuiBtn');
    const bgBanner = document.getElementById('bsBodyGenBanner');
    const bgText = document.getElementById('bsBodyGenText');
    const notice = document.getElementById('bsNoticeBox');
    const ws = document.getElementById('bsWorkspace');

    if (outBadge) {
      const nNif = d.outputNifCount || 0;
      const nTri = d.outputTriCount || 0;
      if (nNif > 0 || nTri > 0) {
        const sizeStr = formatBytesCompactBs(d.outputTotalBytes || 0);
        outBadge.textContent = `Слой VFS: ${nNif} .nif / ${nTri} .tri (${sizeStr})${d.lastPreset ? ' • ' + d.lastPreset : ''}`;
        outBadge.classList.add('active');
      } else {
        outBadge.textContent = 'Слой VFS: ещё не собран';
        outBadge.classList.remove('active');
      }
    }
    if (clearBtn) clearBtn.classList.toggle('hidden', !((d.outputNifCount || 0) > 0 || (d.outputTriCount || 0) > 0 || d.outputLayerMounted));
    if (openGuiBtn) openGuiBtn.disabled = !(d.supported && d.bodySlideFound);

    if (!d.supported) {
      if (exeBadge) { exeBadge.textContent = `Движок: ${d.engineId || '?'}`; exeBadge.className = 'bs-pill warn'; }
      if (srcBadge) srcBadge.textContent = 'BodySlide не используется';
      if (bgBanner) bgBanner.classList.add('hidden');
      if (ws) ws.classList.add('hidden');
      if (notice) {
        notice.classList.remove('hidden');
        notice.innerHTML = `<div>${escHtml(bsT('bodyStudio.unsupported', 'BodySlide поддерживается на играх Creation / Gamebryo (Fallout 4, Skyrim SE/LE/VR, Fallout 3/NV, Oblivion, Starfield). Для текущего движка этот инструмент не требуется.'))}</div>`;
      }
      updateBsBuildButton();
      return;
    }

    if (exeBadge) {
      if (d.bodySlideFound) {
        exeBadge.textContent = `✓ BodySlide подключён (${d.targetGameTag || d.engineId})`;
        exeBadge.className = 'bs-pill ok';
      } else {
        exeBadge.textContent = '⚠ BodySlide.exe не найден в профиле';
        exeBadge.className = 'bs-pill warn';
      }
    }
    if (srcBadge) {
      const pCount = (d.presets || []).length;
      const oCount = (d.outfits || []).length;
      srcBadge.textContent = `Источников: ${d.sourceLayerCount || 0} • Пресетов: ${pCount} • Одежды: ${oCount}`;
    }

    if (!d.bodySlideFound) {
      if (ws) ws.classList.add('hidden');
      if (bgBanner) bgBanner.classList.add('hidden');
      if (notice) {
        notice.classList.remove('hidden');
        notice.innerHTML = `<div>${escHtml(bsT('bodyStudio.notFound', 'BodySlide и Outfit Studio ещё не найдены в этом профиле. Установи мод «BodySlide and Outfit Studio» в профиль или привяжи его через Tool Hub — STRATUM подхватит его автоматически!'))}</div>
          <div><button class="action-btn violet small" id="bsGoToolHubBtn">🛠 Открыть Утилиты / Tool Hub</button></div>`;
        const goBtn = document.getElementById('bsGoToolHubBtn');
        if (goBtn) goBtn.onclick = () => { closeBodyStudioModal(); openToolsModal(); };
      }
      updateBsBuildButton();
      return;
    }

    if (notice) notice.classList.add('hidden');
    if (ws) ws.classList.remove('hidden');

    if (bgBanner && bgText) {
      if (d.bodyGenDetected) {
        const modLbl = d.bodyGenModName || 'BodyGen';
        bgText.innerHTML = `<strong>⚠ Обнаружен BodyGen / рандомайзер фигур (${escHtml(modLbl)}):</strong> чтобы в игре не «рвало» грудь и одежду от двойного морфинга, выбери базовый пресет <strong>Zeroed Sliders</strong> и оставь включёнными морфы <code>.tri</code>!`;
        bgBanner.classList.remove('hidden');
      } else {
        bgBanner.classList.add('hidden');
      }
    }

    // Populate group dropdown
    const grpSel = document.getElementById('bsGroupFilter');
    if (grpSel) {
      const prev = bsState.groupFilter;
      const allLbl = escHtml(bsT('bodyStudio.allGroups', 'Все группы'));
      grpSel.innerHTML = `<option value="">${allLbl} (${(d.outfits || []).length})</option>` +
        (d.groups || []).map(g => `<option value="${escHtml(g.name)}">${escHtml(g.name)} (${g.memberCount})</option>`).join('');
      if (prev && (d.groups || []).some(g => g.name === prev)) grpSel.value = prev;
      else bsState.groupFilter = '';
    }

    // Default selection: last preset or recommended Zeroed preset (if BodyGen) or first preset
    const presets = d.presets || [];
    if (!bsState.selectedPreset || !presets.some(p => p.name === bsState.selectedPreset)) {
      let pick = null;
      if (d.lastPreset) pick = presets.find(p => p.name === d.lastPreset);
      if (!pick && d.bodyGenDetected && d.recommendedPreset) pick = presets.find(p => p.name === d.recommendedPreset);
      if (!pick && presets.length) pick = presets[0];
      bsState.selectedPreset = pick ? pick.name : '';
      bsState.selectedPresetXml = pick ? (pick.xmlPath || '') : '';
    }

    // Default outfits: select all if nothing selected yet
    const outfits = d.outfits || [];
    if (bsState.selectedOutfits.size === 0 && outfits.length > 0) {
      for (const o of outfits) bsState.selectedOutfits.add(o.name);
    } else {
      const valid = new Set(outfits.map(o => o.name));
      for (const k of Array.from(bsState.selectedOutfits)) {
        if (!valid.has(k)) bsState.selectedOutfits.delete(k);
      }
    }

    renderBsPresets();
    renderBsOutfits();
    updateBsBuildButton();
  }

  async function inspectBodyStudio() {
    if (!state.activeProfileId) return;
    const exeBadge = document.getElementById('bsExeBadge');
    if (exeBadge) { exeBadge.textContent = 'Сканирование пресетов и одежды...'; exeBadge.className = 'bs-pill'; }
    try {
      const d = await api('/api/bodystudio/inspect?profileId=' + encodeURIComponent(state.activeProfileId));
      renderBsInspection(d);
    } catch (e) {
      showToast('Body Studio: ' + e.message);
    }
  }

  function stopBsPolling() {
    if (bsState.pollTimer) {
      clearInterval(bsState.pollTimer);
      bsState.pollTimer = null;
    }
  }

  function pollBodyStudioStatus() {
    stopBsPolling();
    bsState.pollTimer = setInterval(async () => {
      try {
        const st = await api('/api/bodystudio/status');
        const wrap = document.getElementById('bsProgressWrap');
        const fill = document.getElementById('bsProgressFill');
        const lbl = document.getElementById('bsProgressLabel');
        const cnt = document.getElementById('bsProgressCounters');
        const cancelBtn = document.getElementById('bsCancelBtn');
        if (wrap) wrap.classList.remove('hidden');

        const pct = st.batchTotal > 0 ? Math.min(100, Math.round((st.batchIndex / st.batchTotal) * 100)) : (st.done ? 100 : 12);
        if (fill) fill.style.width = (st.done ? 100 : Math.max(8, pct)) + '%';
        if (lbl) {
          lbl.textContent = st.running
            ? `Батч ${st.batchIndex || 1}/${st.batchTotal || '?'} • ${st.currentLabel || 'Сборка...'}`
            : (st.buildOk ? `✓ Готово за ${((st.elapsedMs || 0) / 1000).toFixed(1)} с — слой BodySlide_Output подключён в VFS!`
              : (st.cancelled ? 'Сборка остановлена' : `⚠ ${st.error || 'Ошибка сборки'}`));
        }
        if (cnt) cnt.textContent = `${st.nifCount || 0} .nif • ${st.triCount || 0} .tri`;

        if (!st.running && st.done) {
          stopBsPolling();
          bsState.building = false;
          if (cancelBtn) cancelBtn.classList.add('hidden');
          updateBsBuildButton();
          if (st.buildOk) {
            showToast(`Body Studio: собрано ${st.nifCount} .nif и ${st.triCount} .tri в изолированный слой VFS!`);
            await inspectBodyStudio();
            await loadProfiles(state.activeProfileId);
          } else if (st.cancelled) {
            showToast('Body Studio: сборка отменена');
          } else {
            showToast('Body Studio: ' + (st.error || 'ошибка'));
          }
        }
      } catch (_) {}
    }, 550);
  }

  async function openBodyStudioModal() {
    if (!state.activeProfileId) {
      showToast('Сначала выбери профиль игры');
      return;
    }
    const modal = document.getElementById('bodyStudioModal');
    if (!modal) return;
    modal.classList.remove('hidden');
    bsState.presetQuery = '';
    bsState.outfitQuery = '';
    bsState.presetFilter = 'all';
    const ps = document.getElementById('bsPresetSearch');
    const os = document.getElementById('bsOutfitSearch');
    if (ps) ps.value = '';
    if (os) os.value = '';
    document.querySelectorAll('#bsPresetFilters .bs-chip').forEach(c => {
      c.classList.toggle('active', c.getAttribute('data-bs-pfilter') === 'all');
    });
    await inspectBodyStudio();
    try {
      const st = await api('/api/bodystudio/status');
      if (st.running) {
        bsState.building = true;
        document.getElementById('bsCancelBtn')?.classList.remove('hidden');
        updateBsBuildButton();
        pollBodyStudioStatus();
      }
    } catch (_) {}
  }

  function closeBodyStudioModal() {
    stopBsPolling();
    document.getElementById('bodyStudioModal')?.classList.add('hidden');
  }

  function wireBodyStudioModal() {
    document.getElementById('bsCloseBtn')?.addEventListener('click', closeBodyStudioModal);
    document.getElementById('bodyStudioModal')?.addEventListener('click', (e) => {
      if (e.target && e.target.id === 'bodyStudioModal') closeBodyStudioModal();
    });
    document.getElementById('bsRefreshBtn')?.addEventListener('click', () => inspectBodyStudio());

    document.getElementById('bsPresetSearch')?.addEventListener('input', (e) => {
      bsState.presetQuery = e.target.value || '';
      renderBsPresets();
    });
    document.querySelectorAll('#bsPresetFilters .bs-chip').forEach(btn => {
      btn.addEventListener('click', () => {
        bsState.presetFilter = btn.getAttribute('data-bs-pfilter') || 'all';
        document.querySelectorAll('#bsPresetFilters .bs-chip').forEach(c => c.classList.toggle('active', c === btn));
        renderBsPresets();
      });
    });

    document.getElementById('bsOutfitSearch')?.addEventListener('input', (e) => {
      bsState.outfitQuery = e.target.value || '';
      renderBsOutfits();
    });
    document.getElementById('bsGroupFilter')?.addEventListener('change', (e) => {
      bsState.groupFilter = e.target.value || '';
      renderBsOutfits();
    });

    document.getElementById('bsSelectAllBtn')?.addEventListener('click', () => {
      for (const o of getFilteredBsOutfits()) bsState.selectedOutfits.add(o.name);
      renderBsOutfits();
    });
    document.getElementById('bsSelectBodyBtn')?.addEventListener('click', () => {
      bsState.selectedOutfits.clear();
      const all = (bsState.data && Array.isArray(bsState.data.outfits)) ? bsState.data.outfits : [];
      for (const o of all) if (o.isBody) bsState.selectedOutfits.add(o.name);
      renderBsOutfits();
    });
    document.getElementById('bsSelectNoneBtn')?.addEventListener('click', () => {
      for (const o of getFilteredBsOutfits()) bsState.selectedOutfits.delete(o.name);
      renderBsOutfits();
    });

    document.getElementById('bsPickZeroedBtn')?.addEventListener('click', () => {
      const presets = (bsState.data && Array.isArray(bsState.data.presets)) ? bsState.data.presets : [];
      const z = presets.find(p => p.name === bsState.data.recommendedPreset) || presets.find(p => p.isZeroed);
      if (z) {
        bsState.selectedPreset = z.name;
        bsState.selectedPresetXml = z.xmlPath || '';
        const chk = document.getElementById('bsBuildMorphsChk');
        if (chk) chk.checked = true;
        renderBsPresets();
        updateBsBuildButton();
        showToast(`Выбран пресет «${z.name}» + морфы .tri`);
      }
    });

    document.getElementById('bsBuildBtn')?.addEventListener('click', async () => {
      if (!state.activeProfileId || !bsState.selectedPreset || bsState.selectedOutfits.size === 0 || bsState.building) return;
      const buildMorphs = !!document.getElementById('bsBuildMorphsChk')?.checked;
      const cleanOutput = !!document.getElementById('bsCleanOutputChk')?.checked;
      bsState.building = true;
      updateBsBuildButton();
      document.getElementById('bsCancelBtn')?.classList.remove('hidden');
      const wrap = document.getElementById('bsProgressWrap');
      if (wrap) wrap.classList.remove('hidden');
      const lbl = document.getElementById('bsProgressLabel');
      if (lbl) lbl.textContent = `Запуск BodySlide для «${bsState.selectedPreset}» (${bsState.selectedOutfits.size} шт.)...`;
      try {
        const r = await api('/api/bodystudio/build', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({
            profileId: state.activeProfileId,
            presetName: bsState.selectedPreset,
            presetXmlPath: bsState.selectedPresetXml,
            mode: 'outfits',
            outfits: Array.from(bsState.selectedOutfits),
            buildMorphs,
            cleanOutput
          })
        });
        if (r.ok) {
          pollBodyStudioStatus();
        } else {
          bsState.building = false;
          document.getElementById('bsCancelBtn')?.classList.add('hidden');
          updateBsBuildButton();
          showToast('Body Studio: ' + (r.error || 'не удалось запустить сборку'));
        }
      } catch (e) {
        bsState.building = false;
        document.getElementById('bsCancelBtn')?.classList.add('hidden');
        updateBsBuildButton();
        showToast('Body Studio: ' + e.message);
      }
    });

    document.getElementById('bsCancelBtn')?.addEventListener('click', async () => {
      try {
        await api('/api/bodystudio/cancel', { method: 'POST' });
        showToast('Остановка BodySlide...');
      } catch (_) {}
    });

    document.getElementById('bsClearBtn')?.addEventListener('click', async () => {
      if (!state.activeProfileId || bsState.building) return;
      try {
        const r = await api('/api/bodystudio/clear', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ profileId: state.activeProfileId })
        });
        if (r.ok) {
          showToast('Изолированный слой BodySlide_Output удалён — моды и игра не тронуты!');
          await inspectBodyStudio();
          await loadProfiles(state.activeProfileId);
        } else {
          showToast('Body Studio: ' + (r.error || 'ошибка очистки'));
        }
      } catch (e) {
        showToast('Body Studio: ' + e.message);
      }
    });

    document.getElementById('bsOpenGuiBtn')?.addEventListener('click', async () => {
      if (!state.activeProfileId) return;
      try {
        const r = await api('/api/bodystudio/open-gui', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ profileId: state.activeProfileId })
        });
        if (r.ok) {
          showToast(L('BodySlide запущен внутри StratumVFS со всеми активными модами!', 'BodySlide launched inside StratumVFS with all active mods!'));
        } else {
          showToast('Body Studio: ' + (r.error || L('не удалось открыть BodySlide', 'failed to launch BodySlide')));
        }
      } catch (e) {
        showToast('Body Studio: ' + e.message);
      }
    });
  }

  // ---- BOOT SEQUENCE (Settings + i18n first, then profiles & live telemetry) ----
  async function boot() {
    try {
      const cfgResp = await api('/api/settings');
      if (cfgResp.settings) state.settings = Object.assign(state.settings, cfgResp.settings);
      if (cfgResp.system) state.systemInfo = cfgResp.system;
    } catch (_) {}

    await i18n.init(state.settings.language || 'en', TOKEN);
    initTactileUi();
    wireBodyStudioModal();
    syncSettingsUI();
    state.mode = (state.settings.defaultMode === 'architect') ? 'architect' : 'player';
    applyUxModeBodyClass();
    switchView(state.mode);

    try {
      await loadProfiles();
      await Promise.allSettled([loadEngines(false), loadStorageDrives(), loadNexusAccount(true)]);
      updateSidebarLiveSummary();
      const emptyWel = document.getElementById('playerEmptyWelcome');
      const gpBar = document.getElementById('playerGamePathBar');
      const hasProfiles = (state.profiles && state.profiles.length > 0);
      if (emptyWel) emptyWel.classList.toggle('hidden', hasProfiles);
      if (gpBar) gpBar.classList.toggle('hidden', !hasProfiles);
      if (!state.settings.onboardingDone) {
        openOnboardingWizard(1);
      }
    } catch (e) {
      document.getElementById('modList').innerHTML = `<div class="loading-state">${t('toast.backendError', { err: e.message })}</div>`;
    }
    pollTelemetry();
    setInterval(pollTelemetry, 1200);
    setTimeout(() => checkOtaUpdates(false), 2500);
  }

  boot();
})();
