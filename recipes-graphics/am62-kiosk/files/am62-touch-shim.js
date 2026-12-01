/**
 * am62-touch-shim.js - Drop-in CSP-safe On-Screen Keyboard trigger for WPE WebKit / Cog
 *
 * Transport priority:
 *   1. Native Wayland `zwp_text_input_v3` -> `zwp_input_method_v2` (PRIMARY):
 *      Whenever Cog/WPE WebKit binds `text-input-v3` with Sway + `am62-osk`, input focus
 *      and keyboard visibility are handled natively at the Wayland compositor level,
 *      bypassing browser Content-Security-Policy (CSP) completely.
 *   2. JS HTTP fallback (`http://127.0.0.1:47291/osk`):
 *      Bridges web text focus events for pages or WPE builds without `text-input-v3`:
 *        - Capture-phase `focusin` / `focusout` listeners (handles shadow-DOM and
 *          stopped-propagation inputs).
 *        - 130 ms debounce on hide/show transitions to eliminate keyboard flicker when
 *          tapping directly from one text field to another.
 *        - Layout selection from `inputMode` / `type`: url, email, numeric, password, pin, text.
 *        - Automatically centers the focused control via `scrollIntoView({ block: 'center' })`
 *          after Sway resizes the Cog tiled viewport for `am62-osk`'s exclusive zone.
 *        - CSP-safe degradation on remote sensor pages (e.g. 169.254.254.x):
 *          Listens for `securitypolicyviolation` targeting `127.0.0.1:47291`. If `connect-src`
 *          blocks `fetch(..., { mode: 'no-cors' })`, automatically falls back to an `Image`
 *          beacon (works when `img-src` permits it). If a hard CSP block is confirmed on both
 *          paths, stops spamming blocked requests and dispatches a single informative
 *          `am62:osk-csp-blocked` CustomEvent so the page or a Sway keybind/touch-edge gesture
 *          can toggle `am62-osk`.
 *
 * Usage:
 *   <script src="/am62-kiosk/am62-touch-shim.js" defer></script>
 *
 * SPDX-License-Identifier: MIT
 */
(function initAM62TouchShim(global) {
  'use strict';

  if (global.AM62TouchShim) {
    return;
  }

  const OSK_ENDPOINT = global.AM62_OSK_ENDPOINT || 'http://127.0.0.1:47291/osk';
  const DEBOUNCE_MS = 130;
  const SCROLL_SETTLE_MS = 180;

  let endpointOrigin = 'http://127.0.0.1:47291';
  try {
    endpointOrigin = new global.URL(OSK_ENDPOINT).origin;
  } catch (_err) {
    /* Fallback to default 127.0.0.1:47291 origin */
  }

  const NON_TEXT_INPUT_TYPES = new Set([
    'button',
    'checkbox',
    'color',
    'file',
    'hidden',
    'image',
    'radio',
    'range',
    'reset',
    'submit',
  ]);

  let debounceTimer = null;
  let scrollTimer = null;
  let oskVisible = false;
  let lastLayout = null;
  let activeElement = null;

  /* CSP-aware transport state: 'fetch' -> 'image' -> 'blocked' */
  let transportMode = 'fetch';
  let cspBlocked = false;
  let cspEventEmitted = false;
  let lastAttemptedUrl = null;
  let beaconSeq = 0;

  function isTextEditable(el) {
    if (!el || el.nodeType !== 1) {
      return false;
    }
    if (el.disabled || el.readOnly) {
      return false;
    }
    if (el.getAttribute('data-am62-osk') === 'none') {
      return false;
    }

    const tag = el.tagName;
    if (tag === 'TEXTAREA') {
      return true;
    }
    if (tag === 'INPUT') {
      const type = (el.getAttribute('type') || 'text').toLowerCase();
      return !NON_TEXT_INPUT_TYPES.has(type);
    }
    if (el.isContentEditable) {
      return true;
    }
    return false;
  }

  function detectLayout(el) {
    const explicit = (el.getAttribute('data-am62-osk-layout') || '').toLowerCase();
    if (explicit) {
      return explicit;
    }

    const inputMode = (el.inputMode || el.getAttribute('inputmode') || '').toLowerCase();
    const type = (el.tagName === 'INPUT' ? (el.getAttribute('type') || 'text') : 'text').toLowerCase();

    if (type === 'password') {
      if (inputMode === 'numeric' || inputMode === 'decimal' || inputMode === 'tel') {
        return 'pin';
      }
      return 'password';
    }
    if (inputMode === 'url' || type === 'url') {
      return 'url';
    }
    if (inputMode === 'email' || type === 'email') {
      return 'email';
    }
    if (
      inputMode === 'numeric' ||
      inputMode === 'decimal' ||
      inputMode === 'tel' ||
      type === 'number' ||
      type === 'tel'
    ) {
      return 'numeric';
    }
    return 'text';
  }

  function sendViaImageBeacon(url) {
    if (typeof global.Image !== 'function') {
      return;
    }
    try {
      beaconSeq += 1;
      const img = new global.Image();
      img.referrerPolicy = 'no-referrer';
      const sep = url.indexOf('?') >= 0 ? '&' : '?';
      img.src = `${url}${sep}_t=${beaconSeq}`;
    } catch (_err) {
      /* Ignore synchronous Image errors */
    }
  }

  function sendViaFetch(url) {
    if (typeof global.fetch !== 'function') {
      transportMode = 'image';
      sendViaImageBeacon(url);
      return;
    }
    try {
      global.fetch(url, {
        method: 'GET',
        mode: 'no-cors',
        cache: 'no-store',
        keepalive: true,
      }).catch(function ignoreNetworkError() {
        /* OSK daemon may be absent during desktop dev or DRM-only mode */
      });
    } catch (_err) {
      /* Ignore synchronous fetch errors */
    }
  }

  function emitCspBlockedEvent(event) {
    if (cspEventEmitted) {
      return;
    }
    cspEventEmitted = true;
    const detail = {
      endpoint: OSK_ENDPOINT,
      blockedURI: event.blockedURI || '',
      violatedDirective: event.violatedDirective || '',
      effectiveDirective: event.effectiveDirective || '',
      hint: 'Use native Wayland text-input-v3 or Sway manual toggle (curl http://127.0.0.1:47291/osk?show=toggle).',
    };
    try {
      const customEv = new global.CustomEvent('am62:osk-csp-blocked', {
        bubbles: true,
        composed: true,
        detail,
      });
      global.document.dispatchEvent(customEv);
    } catch (_err) {
      /* Ignore CustomEvent dispatch errors on restricted runtimes */
    }
  }

  function isOskCspViolation(event) {
    const blocked = String(event.blockedURI || '');
    if (!blocked) {
      return false;
    }
    return (
      blocked.indexOf('127.0.0.1:47291') !== -1 ||
      blocked.indexOf(endpointOrigin) === 0 ||
      blocked.indexOf(OSK_ENDPOINT) === 0
    );
  }

  function onSecurityPolicyViolation(event) {
    if (cspBlocked || !isOskCspViolation(event)) {
      return;
    }

    const directive = String(
      event.effectiveDirective || event.violatedDirective || ''
    ).toLowerCase();

    if (transportMode === 'fetch' && directive.indexOf('img-src') === -1) {
      /* connect-src (or default-src during fetch) blocked fetch(); try Image beacon */
      transportMode = 'image';
      if (lastAttemptedUrl) {
        sendViaImageBeacon(lastAttemptedUrl);
      }
      return;
    }

    /* Image beacon also blocked (or img-src directly blocked): hard CSP block */
    transportMode = 'blocked';
    cspBlocked = true;
    emitCspBlockedEvent(event);
  }

  function sendOskState(action, layout, meta) {
    if (cspBlocked) {
      return;
    }

    /* Matches am62-osk's am62_osk_parse_http_request() wire contract:
     *   GET /osk?show=<1|0|toggle>&mode=<layout>&privacy=<1|0>
     * Uses a CORS-simple GET (mode: 'no-cors', cache: 'no-store') so cross-origin
     * kiosk pages never stall on an OPTIONS preflight round-trip. */
    const showParam = action === 'show' ? '1' : action === 'toggle' ? 'toggle' : '0';
    const modeParam = encodeURIComponent(layout || 'text');
    const isPrivacy = Boolean(
      (meta && meta.password) || layout === 'password' || layout === 'pin'
    );
    const sep = OSK_ENDPOINT.indexOf('?') >= 0 ? '&' : '?';
    const url =
      action === 'hide'
        ? `${OSK_ENDPOINT}${sep}show=0`
        : `${OSK_ENDPOINT}${sep}show=${showParam}&mode=${modeParam}&privacy=${isPrivacy ? '1' : '0'}`;

    lastAttemptedUrl = url;

    if (transportMode === 'image') {
      sendViaImageBeacon(url);
    } else {
      sendViaFetch(url);
    }
  }

  function scheduleShow(el) {
    if (debounceTimer !== null) {
      global.clearTimeout(debounceTimer);
      debounceTimer = null;
    }

    const layout = detectLayout(el);
    const inputType = (el.tagName === 'INPUT' ? (el.getAttribute('type') || 'text') : el.tagName.toLowerCase()).toLowerCase();
    const isPassword = layout === 'password' || layout === 'pin' || inputType === 'password';
    activeElement = el;

    debounceTimer = global.setTimeout(function emitShow() {
      debounceTimer = null;
      if (!oskVisible || lastLayout !== layout) {
        oskVisible = true;
        lastLayout = layout;
        sendOskState('show', layout, { password: isPassword, inputType });
      }

      if (scrollTimer !== null) {
        global.clearTimeout(scrollTimer);
      }
      scrollTimer = global.setTimeout(function centerInput() {
        scrollTimer = null;
        if (activeElement && typeof activeElement.scrollIntoView === 'function') {
          try {
            activeElement.scrollIntoView({
              behavior: 'smooth',
              block: 'center',
              inline: 'nearest',
            });
          } catch (_err) {
            activeElement.scrollIntoView({ block: 'center' });
          }
        }
      }, SCROLL_SETTLE_MS);
    }, DEBOUNCE_MS);
  }

  function scheduleHide() {
    if (debounceTimer !== null) {
      global.clearTimeout(debounceTimer);
      debounceTimer = null;
    }

    debounceTimer = global.setTimeout(function emitHide() {
      debounceTimer = null;
      const current = global.document.activeElement;
      if (isTextEditable(current)) {
        return;
      }
      activeElement = null;
      if (oskVisible) {
        oskVisible = false;
        lastLayout = null;
        sendOskState('hide', 'text', {});
      }
    }, DEBOUNCE_MS);
  }

  function onFocusIn(event) {
    const target = event.composedPath ? event.composedPath()[0] : event.target;
    if (isTextEditable(target)) {
      scheduleShow(target);
    } else if (oskVisible) {
      scheduleHide();
    }
  }

  function onFocusOut() {
    scheduleHide();
  }

  function onVisibilityChange() {
    if (global.document.hidden && oskVisible) {
      oskVisible = false;
      lastLayout = null;
      sendOskState('hide', 'text', {});
    }
  }

  global.document.addEventListener('securitypolicyviolation', onSecurityPolicyViolation, true);
  global.document.addEventListener('focusin', onFocusIn, true);
  global.document.addEventListener('focusout', onFocusOut, true);
  global.document.addEventListener('visibilitychange', onVisibilityChange, false);

  global.AM62TouchShim = {
    endpoint: OSK_ENDPOINT,
    get transport() {
      return transportMode;
    },
    isCspBlocked() {
      return cspBlocked;
    },
    show(layout) {
      oskVisible = true;
      lastLayout = layout || 'text';
      sendOskState('show', lastLayout, {
        password: lastLayout === 'password' || lastLayout === 'pin',
      });
    },
    hide() {
      oskVisible = false;
      lastLayout = null;
      sendOskState('hide', 'text', {});
    },
    destroy() {
      global.document.removeEventListener('securitypolicyviolation', onSecurityPolicyViolation, true);
      global.document.removeEventListener('focusin', onFocusIn, true);
      global.document.removeEventListener('focusout', onFocusOut, true);
      global.document.removeEventListener('visibilitychange', onVisibilityChange, false);
      if (debounceTimer !== null) {
        global.clearTimeout(debounceTimer);
      }
      if (scrollTimer !== null) {
        global.clearTimeout(scrollTimer);
      }
      delete global.AM62TouchShim;
    },
  };
})(window);
