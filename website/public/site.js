(function () {
  var THEME_KEY = "lube-theme";

  function resolveInitialTheme() {
    try {
      var saved = localStorage.getItem(THEME_KEY);
      if (saved === "light" || saved === "dark") return saved;
    } catch (_) {}
    return "dark";
  }

  function applyTheme(theme, persist) {
    var next = theme === "light" ? "light" : "dark";
    document.documentElement.setAttribute("data-theme", next);
    if (persist) {
      try { localStorage.setItem(THEME_KEY, next); } catch (_) {}
    }
    var toggles = document.querySelectorAll("[data-theme-toggle]");
    var label = next === "light" ? "Switch to dark theme" : "Switch to light theme";
    for (var i = 0; i < toggles.length; i++) {
      toggles[i].setAttribute("title", label);
      toggles[i].setAttribute("aria-label", label);
    }
  }

  // Apply persisted theme immediately on script execution
  applyTheme(resolveInitialTheme(), false);

  function ensureCodeCopyButtons() {
    var pres = document.querySelectorAll(".doc-prose pre, .code-card pre");
    for (var j = 0; j < pres.length; j++) {
      var pre = pres[j];
      if (pre.parentElement && pre.parentElement.classList.contains("pre-wrap")) continue;
      if (pre.parentElement && pre.parentElement.querySelector("[data-copy]")) continue;
      var wrap = document.createElement("div");
      wrap.className = "pre-wrap";
      pre.parentNode.insertBefore(wrap, pre);
      wrap.appendChild(pre);
      var b = document.createElement("button");
      b.type = "button";
      b.className = "copy-btn";
      b.textContent = "Copy";
      b.setAttribute("data-copy", "");
      wrap.appendChild(b);
    }
  }

  // Event delegation keeps theme toggle, mobile nav, and copy buttons working across live WebSocket updates
  document.addEventListener("click", function (e) {
    var themeBtn = e.target.closest("[data-theme-toggle]");
    if (themeBtn) {
      var cur = document.documentElement.getAttribute("data-theme") === "light" ? "light" : "dark";
      applyTheme(cur === "light" ? "dark" : "light", true);
      return;
    }

    var navToggle = e.target.closest("#nav-toggle");
    if (navToggle) {
      var links = document.getElementById("nav-links");
      if (links) links.classList.toggle("open");
      return;
    }

    var rateBtn = e.target.closest("[data-vid-rate]");
    if (rateBtn) {
      var rate = parseFloat(rateBtn.getAttribute("data-vid-rate") || "1");
      var frame = rateBtn.closest(".ide-frame");
      var vid = frame ? frame.querySelector("video") : null;
      if (vid && rate > 0) {
        vid.playbackRate = rate;
        if (vid.paused) vid.play().catch(function () {});
      }
      if (frame) {
        var btns = frame.querySelectorAll("[data-vid-rate]");
        for (var k = 0; k < btns.length; k++) btns[k].classList.remove("active");
      }
      rateBtn.classList.add("active");
      return;
    }

    var copyBtn = e.target.closest("[data-copy]");
    if (copyBtn) {
      var targetId = copyBtn.getAttribute("data-copy");
      var text = "";
      if (targetId && targetId.charAt(0) === "#") {
        var el = document.querySelector(targetId);
        if (el) text = el.textContent || "";
      } else if (targetId) {
        text = targetId;
      } else {
        var pre = copyBtn.parentElement && copyBtn.parentElement.querySelector("pre");
        text = pre ? (pre.textContent || "") : "";
      }
      if (!text || !navigator.clipboard) return;
      navigator.clipboard.writeText(text.trim()).then(function () {
        var orig = copyBtn.textContent;
        copyBtn.textContent = "Copied!";
        copyBtn.classList.add("copied");
        setTimeout(function () {
          copyBtn.textContent = orig === "Copied!" ? "Copy" : orig;
          copyBtn.classList.remove("copied");
        }, 1400);
      });
    }
  });

  function init() {
    applyTheme(resolveInitialTheme(), false);
    ensureCodeCopyButtons();
    var root = document.getElementById("lube");
    if (root && typeof MutationObserver !== "undefined") {
      var obs = new MutationObserver(function () { ensureCodeCopyButtons(); });
      obs.observe(root, { childList: true, subtree: true });
    }
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", init);
  } else {
    init();
  }
})();
