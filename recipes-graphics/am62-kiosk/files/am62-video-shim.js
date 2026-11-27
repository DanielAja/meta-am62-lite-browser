/**
 * am62-video-shim.js - Drop-in <am62-video> Web Component for External Hole-Punching
 *
 * Designed for WPE WebKit built with `-DUSE_EXTERNAL_HOLEPUNCH=ON` on TI AM62x (tidss):
 *   - Renders a transparent cutout ("hole punch") over the element's bounding box so the
 *     native GStreamer `waylandsink` / `kmssink` NV12 hardware overlay plane shows directly
 *     through without WebKit GPU texture copies.
 *   - Uses ResizeObserver + IntersectionObserver + scroll/resize listeners to track screen
 *     coordinates (scaled by devicePixelRatio) and synchronize `(x, y, w, h, visible)` to
 *     the native video pipeline control endpoint and via a `am62-video-rect` CustomEvent.
 *
 * Usage:
 *   <script src="/am62-kiosk/am62-video-shim.js" defer></script>
 *   <am62-video
 *     stream-url="udp://127.0.0.1:5006"
 *     control-url="http://127.0.0.1:47292/video/rect"
 *     style="width: 100%; aspect-ratio: 16 / 9;">
 *   </am62-video>
 *
 * SPDX-License-Identifier: MIT
 */
(function initAM62VideoShim(global) {
  'use strict';

  if (!global.customElements || global.customElements.get('am62-video')) {
    return;
  }

  const DEFAULT_CONTROL_URL = 'http://127.0.0.1:47292/video/rect';

  class AM62VideoElement extends HTMLElement {
    static get observedAttributes() {
      return ['stream-url', 'control-url', 'aspect-ratio', 'z-order'];
    }

    constructor() {
      super();
      this._shadow = this.attachShadow({ mode: 'open' });
      this._shadow.innerHTML = `
        <style>
          :host {
            display: block;
            position: relative;
            background: transparent !important;
            overflow: hidden;
            contain: layout style;
          }
          .am62-hole {
            width: 100%;
            height: 100%;
            background: transparent !important;
            pointer-events: none;
          }
          .am62-overlay-slot {
            position: absolute;
            inset: 0;
            pointer-events: auto;
          }
        </style>
        <div class="am62-hole" part="hole"></div>
        <div class="am62-overlay-slot" part="overlay"><slot></slot></div>
      `;

      this._isIntersecting = false;
      this._rafId = null;
      this._lastPayloadKey = '';
      this._resizeObserver = null;
      this._intersectionObserver = null;

      this._onViewportChange = this._scheduleSync.bind(this);
      this._onVisibilityChange = this._scheduleSync.bind(this);
    }

    connectedCallback() {
      this._applyAspectRatio();

      if ('ResizeObserver' in global) {
        this._resizeObserver = new global.ResizeObserver(() => this._scheduleSync());
        this._resizeObserver.observe(this);
      }

      if ('IntersectionObserver' in global) {
        this._intersectionObserver = new global.IntersectionObserver(
          (entries) => {
            for (const entry of entries) {
              this._isIntersecting = entry.isIntersecting && entry.intersectionRatio > 0;
            }
            this._scheduleSync();
          },
          { threshold: [0, 0.01, 0.5, 1.0] }
        );
        this._intersectionObserver.observe(this);
      } else {
        this._isIntersecting = true;
      }

      global.addEventListener('scroll', this._onViewportChange, { capture: true, passive: true });
      global.addEventListener('resize', this._onViewportChange, { passive: true });
      global.document.addEventListener('visibilitychange', this._onVisibilityChange);

      this._scheduleSync();
    }

    disconnectedCallback() {
      if (this._resizeObserver) {
        this._resizeObserver.disconnect();
        this._resizeObserver = null;
      }
      if (this._intersectionObserver) {
        this._intersectionObserver.disconnect();
        this._intersectionObserver = null;
      }
      global.removeEventListener('scroll', this._onViewportChange, { capture: true });
      global.removeEventListener('resize', this._onViewportChange);
      global.document.removeEventListener('visibilitychange', this._onVisibilityChange);

      if (this._rafId !== null) {
        global.cancelAnimationFrame(this._rafId);
        this._rafId = null;
      }

      this._emitGeometry({ x: 0, y: 0, w: 0, h: 0, visible: false }, true);
    }

    attributeChangedCallback(name) {
      if (name === 'aspect-ratio') {
        this._applyAspectRatio();
      }
      this._scheduleSync();
    }

    get controlUrl() {
      return this.getAttribute('control-url') || DEFAULT_CONTROL_URL;
    }

    get streamUrl() {
      return this.getAttribute('stream-url') || 'udp://127.0.0.1:5006';
    }

    forceSync() {
      this._lastPayloadKey = '';
      this._scheduleSync();
    }

    _applyAspectRatio() {
      const ar = this.getAttribute('aspect-ratio');
      if (ar) {
        this.style.aspectRatio = ar;
      }
    }

    _scheduleSync() {
      if (this._rafId !== null) {
        return;
      }
      this._rafId = global.requestAnimationFrame(() => {
        this._rafId = null;
        this._syncNow();
      });
    }

    _syncNow() {
      const rect = this.getBoundingClientRect();
      const dpr = global.devicePixelRatio || 1;
      const visible =
        !global.document.hidden &&
        this._isIntersecting &&
        rect.width >= 2 &&
        rect.height >= 2;

      // Align coordinates to even pixels for NV12 4:2:0 tidss hardware plane constraints
      const alignEven = (v) => Math.max(0, Math.round(v) & ~1);

      const geom = {
        x: alignEven(rect.left * dpr),
        y: alignEven(rect.top * dpr),
        w: visible ? alignEven(rect.width * dpr) : 0,
        h: visible ? alignEven(rect.height * dpr) : 0,
        visible,
      };

      this._emitGeometry(geom, false);
    }

    _emitGeometry(geom, force) {
      const payload = {
        x: geom.x,
        y: geom.y,
        w: geom.w,
        h: geom.h,
        visible: geom.visible,
        streamUrl: this.streamUrl,
        zOrder: Number(this.getAttribute('z-order') || 0),
      };

      const key = `${payload.x},${payload.y},${payload.w},${payload.h},${payload.visible},${payload.streamUrl},${payload.zOrder}`;
      if (!force && key === this._lastPayloadKey) {
        return;
      }
      this._lastPayloadKey = key;

      this.dispatchEvent(
        new CustomEvent('am62-video-rect', {
          bubbles: true,
          composed: true,
          detail: payload,
        })
      );

      if (this.getAttribute('control-url') === 'none') {
        return;
      }

      try {
        // Use CORS-simple Content-Type (text/plain) to eliminate OPTIONS preflight
        // roundtrips on resize/scroll; am62-rx-bridge parses the JSON body directly.
        global.fetch(this.controlUrl, {
          method: 'POST',
          mode: 'cors',
          keepalive: true,
          headers: { 'Content-Type': 'text/plain;charset=UTF-8' },
          body: JSON.stringify(payload),
        }).catch(function ignoreBridgeError() {
          /* Native video bridge HTTP endpoint may be disabled or using CustomEvent */
        });
      } catch (_err) {
        /* Ignore synchronous fetch errors */
      }
    }
  }

  global.customElements.define('am62-video', AM62VideoElement);
})(window);
