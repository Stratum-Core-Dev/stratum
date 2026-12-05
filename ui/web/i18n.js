(() => {
  // STRATUM Clean Modular i18n Engine
  // Decouples all UI strings from backend domain data and dynamically loads JSON bundles from /locales/
  const i18n = {
    catalog: [],
    currentCode: 'en',
    fallbackDict: {},
    activeDict: {},
    listeners: [],

    async init(preferredLang, token) {
      try {
        const res = await fetch('/api/locales', { headers: { 'X-Stratum-Token': token || '' } });
        if (res.ok) {
          const data = await res.json();
          this.catalog = data.locales || [];
        }
      } catch (_) {
        this.catalog = [
          { code: 'ru', name: 'Russian', nativeName: 'Русский', badge: 'RU', region: 'CIS / Global' },
          { code: 'en', name: 'English', nativeName: 'English', badge: 'EN', region: 'Global' }
        ];
      }

      // Always preload English as canonical fallback so missing keys in community packs never break UI
      this.fallbackDict = await this._fetchBundle('en');
      const target = preferredLang || 'en';
      await this.setLanguage(target, true);
    },

    async _fetchBundle(code) {
      try {
        const res = await fetch(`/locales/${encodeURIComponent(code)}.json`, { cache: 'no-store' });
        if (!res.ok) return {};
        return await res.json();
      } catch (_) {
        return {};
      }
    },

    async setLanguage(code, silent = false) {
      const exists = this.catalog.some(l => l.code === code);
      const safeCode = exists ? code : (this.catalog.length ? this.catalog[0].code : 'en');
      this.currentCode = safeCode;
      this.activeDict = (safeCode === 'en') ? this.fallbackDict : await this._fetchBundle(safeCode);
      document.documentElement.lang = safeCode;
      document.title = this.t('app.title');
      this.applyDom();
      if (!silent) {
        this.listeners.forEach(fn => { try { fn(safeCode); } catch (_) {} });
      }
      return safeCode;
    },

    getMeta(code) {
      const c = code || this.currentCode;
      return this.catalog.find(l => l.code === c) || { code: c, nativeName: c, badge: c.toUpperCase() };
    },

    t(key, params) {
      let str = this.activeDict[key];
      if (typeof str !== 'string') str = this.fallbackDict[key];
      if (typeof str !== 'string') return key;
      if (params) {
        for (const [k, v] of Object.entries(params)) {
          const val = String(v);
          str = str.replaceAll(`{{${k}}}`, val).replaceAll(`{${k}}`, val);
        }
      }
      return str;
    },

    applyDom(root = document) {
      root.querySelectorAll('[data-i18n]').forEach(el => {
        el.textContent = this.t(el.dataset.i18n);
      });
      root.querySelectorAll('[data-i18n-html]').forEach(el => {
        el.innerHTML = this.t(el.dataset.i18nHtml);
      });
      root.querySelectorAll('[data-i18n-title]').forEach(el => {
        el.setAttribute('title', this.t(el.dataset.i18nTitle));
      });
      root.querySelectorAll('[data-i18n-placeholder]').forEach(el => {
        el.setAttribute('placeholder', this.t(el.dataset.i18nPlaceholder));
      });
    },

    onChange(fn) {
      this.listeners.push(fn);
    }
  };

  window.StratumI18n = i18n;
})();
