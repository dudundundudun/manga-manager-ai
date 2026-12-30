#pragma once

#include <QByteArray>

namespace mma::core {

inline QByteArray phoneLandingPage() {
    return QByteArrayLiteral(R"HTML(<!doctype html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="referrer" content="no-referrer">
<title>Чтение · Manga Manager AI</title>
<link rel="icon" href="data:,">
<style>
*{box-sizing:border-box}
body{margin:0;background:#11131a;color:#f5f6fa;font:15px/1.45 system-ui,sans-serif;overscroll-behavior:none}
header,nav{display:flex;align-items:center;justify-content:space-between;gap:8px;padding:10px 14px;background:#1b1f2b;border-color:#2a3144}
header{position:sticky;top:0;z-index:10;border-bottom:1px solid #2a3144;padding-top:max(10px,env(safe-area-inset-top));flex-wrap:wrap}
.row{display:flex;align-items:center;gap:6px;flex-wrap:wrap}
.title{font-weight:700;max-width:52vw;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
span,button,select{font-variant-numeric:tabular-nums}
.muted{font-size:13px;color:#aeb7cf}
main{max-width:1280px;margin:0 auto;padding:0 0 calc(80px + env(safe-area-inset-bottom))}
#status{margin:16vh auto 0;text-align:center;max-width:28em;padding:18px;color:#dae1f4}
#conflict{display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap;padding:10px 14px;background:#2b2338;border-bottom:1px solid #9f85ff}
#shelf{display:grid;grid-template-columns:repeat(auto-fill,minmax(148px,1fr));gap:12px;padding:14px}
.card{background:#1b1f2c;border:1px solid #2a3144;border-radius:12px;overflow:hidden;display:flex;flex-direction:column;text-align:left;padding:0;color:inherit;cursor:pointer}
.card img{width:100%;aspect-ratio:3/4;object-fit:cover;background:#0e1017;display:block}
.card .meta{padding:8px 10px;display:flex;flex-direction:column;gap:2px}
.card .btitle{font-size:13px;font-weight:600;display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical;overflow:hidden}
.card .bsub{font-size:12px;color:#99a4c2}
#stage{display:flex;justify-content:center;align-items:flex-start;overflow:auto;min-height:60vh;padding:4px}
#spread{display:flex;justify-content:center;align-items:flex-start;gap:4px;margin:0 auto;touch-action:pan-y pinch-zoom}
#spread img{display:block;width:100%;height:auto;max-width:100%;background:#0c0e14;user-select:none;-webkit-user-drag:none}
#spread.dual img{width:50%}
#strip{display:flex;flex-direction:column;align-items:center;gap:6px;margin:0 auto}
.slot{width:100%;min-height:48vh;display:flex;align-items:center;justify-content:center;background:#161923}
.slot img{width:100%;height:auto;display:block}
nav{position:fixed;bottom:0;left:0;right:0;z-index:10;border-top:1px solid #2a3144;padding-bottom:max(10px,env(safe-area-inset-bottom))}
button,select{min-height:38px;border:1px solid #323a50;border-radius:10px;background:#262d3f;color:inherit;font:inherit;font-size:13px;padding:6px 10px;cursor:pointer}
button.primary{background:#b9cafa;border-color:#b9cafa;color:#111a34;font-weight:600}
button.active{background:#9f85ff;border-color:#9f85ff;color:#11131a;font-weight:600}
button:disabled{opacity:.38;cursor:default}
nav button{min-height:44px;flex:1}
select{max-width:44vw}
[hidden]{display:none!important}
</style>
</head>
<body>
<header>
  <div class="row">
    <button id="shelfBtn" hidden>Полка</button>
    <strong class="title" id="heading">Manga Manager AI</strong>
  </div>
  <div class="row" id="tools" hidden>
    <button id="mSingle" class="active" title="Одна страница">1 стр.</button>
    <button id="mSpread" title="Двухстраничный разворот">Разворот</button>
    <button id="mWebtoon" title="Вертикальная лента вебтун">Лента</button>
    <button id="dirBtn" title="Направление чтения">RTL</button>
    <button id="zOut" title="Уменьшить">−</button>
    <button id="zReset" title="Сбросить масштаб">100%</button>
    <button id="zIn" title="Увеличить">+</button>
    <select id="chapterSel" hidden aria-label="Глава"></select>
    <span class="muted" id="counter" aria-live="polite"></span>
  </div>
</header>
<div id="conflict" hidden role="alert">
  <span id="conflictText"></span>
  <div class="row">
    <button id="usePcBtn" class="primary">Взять с ПК</button>
    <button id="keepPhoneBtn">Оставить здесь</button>
  </div>
</div>
<main>
  <p id="status" role="status">Подключение к компьютеру…</p>
  <section id="shelf" hidden aria-label="Выбранные сборники"></section>
  <section id="reader" hidden>
    <div id="stage"><div id="spread"><img id="imgA" hidden alt=""><img id="imgB" hidden alt=""></div></div>
    <div id="strip" hidden></div>
  </section>
</main>
<nav id="nav" hidden>
  <button id="back" disabled>Назад</button>
  <button id="next" class="primary" disabled>Далее</button>
</nav>
)HTML") + QByteArrayLiteral(R"HTML(<script>
(async () => {
    'use strict';
    let token = location.hash.slice(1);
    history.replaceState(null, '', '/');
    const q = s => document.querySelector(s);
    const status = q('#status'), shelf = q('#shelf'), reader = q('#reader');
    const conflictBar = q('#conflict'), conflictText = q('#conflictText');
    const usePcBtn = q('#usePcBtn'), keepPhoneBtn = q('#keepPhoneBtn');
    const stage = q('#stage'), spread = q('#spread'), strip = q('#strip');
    const imgA = q('#imgA'), imgB = q('#imgB'), nav = q('#nav'), tools = q('#tools');
    const heading = q('#heading'), counter = q('#counter'), shelfBtn = q('#shelfBtn');
    const chapterSel = q('#chapterSel'), back = q('#back'), next = q('#next');
    const mSingle = q('#mSingle'), mSpread = q('#mSpread'), mWebtoon = q('#mWebtoon');
    const dirBtn = q('#dirBtn'), zOut = q('#zOut'), zReset = q('#zReset'), zIn = q('#zIn');
    const controller = new AbortController();
    const valid = v => typeof v === 'string' && /^[A-Za-z0-9_-]{43}$/.test(v);
    const denied = 'Сеанс недоступен. Откройте новый QR-код на компьютере.';
    const failed = 'Не удалось загрузить страницу. Проверьте Wi-Fi и откройте новый QR-код.';
    let key = '', books = [], book = null, current = 1, step = 1, deadline = 0, timer;
    let mode = 'single', rtl = true, zoom = 100, pendingConflict = null;
    const savedPos = new Map(), syncRevs = new Map(), activeUrls = new Set(), stripSlots = new Map();
    let stripObserver = null, touchX = null;

    function revokeAll(set = activeUrls) {
        for (const u of set) URL.revokeObjectURL(u);
        set.clear();
    }
    function hideConflict() {
        pendingConflict = null;
        conflictBar.hidden = true;
    }
    function clearImages() {
        imgA.hidden = imgB.hidden = true;
        imgA.removeAttribute('src');
        imgB.removeAttribute('src');
        if (stripObserver) { stripObserver.disconnect(); stripObserver = null; }
        strip.replaceChildren();
        stripSlots.clear();
        revokeAll();
    }
    function end(message) {
        if (controller.signal.aborted) return;
        controller.abort();
        clearTimeout(timer);
        token = key = '';
        books = [];
        book = null;
        hideConflict();
        clearImages();
        shelf.replaceChildren();
        shelf.hidden = reader.hidden = nav.hidden = tools.hidden = shelfBtn.hidden = true;
        counter.textContent = '';
        status.textContent = message;
        status.hidden = false;
    }
    function active() {
        if (deadline && Date.now() >= deadline) end('Время чтения истекло. Получите новый QR-код на компьютере.');
        return !controller.signal.aborted;
    }
    window.addEventListener('pagehide', () => end(denied));
    document.addEventListener('visibilitychange', active);

    function request(path, method, secret) {
        return fetch(path, {method, headers: {Authorization: 'Bearer ' + secret},
            cache: 'no-store', credentials: 'omit', mode: 'same-origin', redirect: 'error',
            referrerPolicy: 'no-referrer', signal: controller.signal});
    }
    async function syncProgress(targetBook, pageNum, force = false, baseOverride = null) {
        if (!active() || !targetBook || !targetBook.revision) return;
        const baseRev = baseOverride !== null ? baseOverride : (syncRevs.get(targetBook.id) || 0);
        const path = '/book/' + targetBook.id + '/progress/' + pageNum + '/' + targetBook.revision + '/' + baseRev + (force ? '/force' : '');
        try {
            const res = await request(path, 'POST', key);
            if (!active()) return;
            if (res.status === 401 || res.status === 403) return end(denied);
            const data = await res.json();
            if (res.ok && data && data.status === 'ok') {
                syncRevs.set(targetBook.id, Number(data.sync_rev || 0));
                if (book && book.id === targetBook.id) hideConflict();
                return;
            }
            if (res.status === 409 && data) {
                if (data.status === 'revision_mismatch') {
                    return end('Сборник обновился на ПК (новая ревизия). Откройте новый QR-код.');
                }
                if (data.status === 'conflict' && book && book.id === targetBook.id) {
                    pendingConflict = {book: targetBook, serverPage: Number(data.server_page || 1),
                        clientPage: Number(data.client_page || pageNum), serverRev: Number(data.sync_rev || 0)};
                    conflictText.textContent = 'Конфликт чтения: на ПК стр. ' + pendingConflict.serverPage +
                        ', здесь стр. ' + pendingConflict.clientPage + '.';
                    usePcBtn.textContent = 'На стр. ' + pendingConflict.serverPage + ' (ПК)';
                    keepPhoneBtn.textContent = 'Оставить стр. ' + pendingConflict.clientPage;
                    conflictBar.hidden = false;
                }
            }
        } catch { /* ignore transient sync error */ }
    }
    async function fetchPngUrl(path) {
        const res = await request(path, 'GET', key);
        if (!res.ok) { end(res.status === 401 || res.status === 403 || res.status === 410 ? denied : failed); return null; }
        const blob = await res.blob();
        if (!active() || blob.type !== 'image/png') { end(failed); return null; }
        const u = URL.createObjectURL(blob);
        activeUrls.add(u);
        return u;
    }
    function applyZoom() {
        zReset.textContent = zoom + '%';
        const w = zoom + '%';
        spread.style.width = w;
        strip.style.width = w;
    }
    function updateModeButtons() {
        mSingle.classList.toggle('active', mode === 'single');
        mSpread.classList.toggle('active', mode === 'spread');
        mWebtoon.classList.toggle('active', mode === 'webtoon');
        dirBtn.textContent = rtl ? 'RTL' : 'LTR';
        back.textContent = rtl ? 'Далее' : 'Назад';
        next.textContent = rtl ? 'Назад' : 'Далее';
    }
    function updateNavState(pushSync = true) {
        if (!book) return;
        savedPos.set(book.id, current);
        const endPage = mode === 'spread' ? Math.min(book.pages, current + step - 1) : current;
        counter.textContent = (endPage > current ? (current + '–' + endPage) : current) + ' / ' + book.pages;
        if (book.chapters && book.chapters.length > 1) {
            let chosen = 0;
            for (let i = 0; i < book.chapters.length; ++i) {
                if (current >= book.chapters[i].start) chosen = i;
            }
            chapterSel.value = String(chosen);
        }
        const canPrev = current > 1, canNext = endPage < book.pages;
        back.disabled = rtl ? !canNext : !canPrev;
        next.disabled = rtl ? !canPrev : !canNext;
        if (pushSync) syncProgress(book, current, false);
    }
)HTML") + QByteArrayLiteral(R"HTML(    async function showSingleOrSpread(num, pushSync = true) {
        if (!active() || !book) return;
        current = Math.max(1, Math.min(book.pages, num));
        step = 1;
        back.disabled = next.disabled = true;
        clearImages();
        stage.hidden = false;
        strip.hidden = true;
        nav.hidden = false;
        status.textContent = 'Загрузка страницы…';
        status.hidden = false;
        try {
            const u1 = await fetchPngUrl('/book/' + book.id + '/page/' + current);
            if (!u1 || !active()) return;
            const probe1 = new Image();
            probe1.src = u1;
            await probe1.decode();
            if (!active()) return;
            let u2 = null;
            const wide1 = probe1.naturalWidth > probe1.naturalHeight * 1.15;
            if (mode === 'spread' && current > 1 && !wide1 && current + 1 <= book.pages) {
                const candidate = await fetchPngUrl('/book/' + book.id + '/page/' + (current + 1));
                if (!candidate || !active()) return;
                const probe2 = new Image();
                probe2.src = candidate;
                await probe2.decode();
                if (!active()) return;
                if (probe2.naturalWidth <= probe2.naturalHeight * 1.15) {
                    u2 = candidate;
                    step = 2;
                } else {
                    URL.revokeObjectURL(candidate);
                    activeUrls.delete(candidate);
                }
            }
            spread.classList.toggle('dual', Boolean(u2));
            if (u2) {
                imgA.src = rtl ? u2 : u1;
                imgB.src = rtl ? u1 : u2;
                imgA.alt = 'Страница ' + (rtl ? current + 1 : current);
                imgB.alt = 'Страница ' + (rtl ? current : current + 1);
                imgA.hidden = imgB.hidden = false;
            } else {
                imgA.src = u1;
                imgA.alt = 'Страница ' + current;
                imgA.hidden = false;
                imgB.hidden = true;
            }
            status.hidden = true;
            reader.hidden = false;
            applyZoom();
            updateNavState(pushSync);
            window.scrollTo(0, 0);
        } catch { end(failed); }
    }
    function buildWebtoon() {
        if (!active() || !book) return;
        clearImages();
        stage.hidden = true;
        strip.hidden = false;
        nav.hidden = true;
        status.hidden = true;
        reader.hidden = false;
        applyZoom();
        for (let p = 1; p <= book.pages; ++p) {
            const box = document.createElement('div');
            box.className = 'slot';
            box.dataset.page = String(p);
            const im = document.createElement('img');
            im.alt = 'Страница ' + p;
            im.hidden = true;
            box.appendChild(im);
            strip.appendChild(box);
            stripSlots.set(p, {box, im, url: '', loading: false});
        }
        async function loadSlot(p) {
            const s = stripSlots.get(p);
            if (!s || s.url || s.loading || !active()) return;
            s.loading = true;
            try {
                const u = await fetchPngUrl('/book/' + book.id + '/page/' + p);
                if (!u || !active()) return;
                s.url = u;
                s.im.src = u;
                await s.im.decode();
                s.im.hidden = false;
            } catch { /* ignore if revoked */ } finally { s.loading = false; }
        }
        function pruneAround(center) {
            for (const [p, s] of stripSlots) {
                if (Math.abs(p - center) > 5 && s.url) {
                    s.im.hidden = true;
                    s.im.removeAttribute('src');
                    URL.revokeObjectURL(s.url);
                    activeUrls.delete(s.url);
                    s.url = '';
                }
            }
        }
        stripObserver = new IntersectionObserver(entries => {
            for (const entry of entries) {
                if (!entry.isIntersecting) continue;
                const p = Number(entry.target.dataset.page);
                const moved = p !== current;
                current = p;
                updateNavState(moved);
                for (let d = -2; d <= 2; ++d) loadSlot(p + d);
                pruneAround(p);
            }
        }, {rootMargin: '600px 0px'});
        for (const [, s] of stripSlots) stripObserver.observe(s.box);
        const startSlot = stripSlots.get(current);
        if (startSlot) startSlot.box.scrollIntoView({block: 'start'});
        loadSlot(current);
        loadSlot(current + 1);
        updateNavState(false);
    }
    function renderReader(pushSync = true) {
        updateModeButtons();
        if (mode === 'webtoon') buildWebtoon();
        else showSingleOrSpread(current, pushSync);
    }
    function goPrev() {
        if (!book) return;
        const delta = (mode === 'spread' && current > 2) ? 2 : 1;
        showSingleOrSpread(Math.max(1, current - delta), true);
    }
    function goNext() {
        if (!book) return;
        if (current + step <= book.pages) showSingleOrSpread(current + step, true);
    }
    function openBook(selected) {
        hideConflict();
        book = selected;
        const initial = (book.progress && book.progress.page >= 1 && book.progress.page <= book.pages) ? book.progress.page : 1;
        current = savedPos.get(book.id) || initial;
        if (!syncRevs.has(book.id)) syncRevs.set(book.id, Number((book.progress && book.progress.sync_rev) || 0));
        shelf.hidden = true;
        tools.hidden = false;
        shelfBtn.hidden = books.length <= 1;
        heading.textContent = book.title || ('Сборник ' + book.id);
        chapterSel.replaceChildren();
        if (book.chapters && book.chapters.length > 1) {
            book.chapters.forEach((ch, idx) => {
                const opt = document.createElement('option');
                opt.value = String(idx);
                opt.textContent = ch.label || ('Глава ' + (idx + 1));
                chapterSel.appendChild(opt);
            });
            chapterSel.hidden = false;
        } else {
            chapterSel.hidden = true;
        }
        renderReader(false);
    }
    async function showShelf() {
        hideConflict();
        clearImages();
        book = null;
        reader.hidden = nav.hidden = tools.hidden = shelfBtn.hidden = true;
        heading.textContent = 'Выбранные сборники';
        status.hidden = true;
        shelf.replaceChildren();
        shelf.hidden = false;
        for (const item of books) {
            const card = document.createElement('button');
            card.type = 'button';
            card.className = 'card';
            const cov = document.createElement('img');
            cov.alt = item.title || ('Сборник ' + item.id);
            const meta = document.createElement('div');
            meta.className = 'meta';
            const bt = document.createElement('div');
            bt.className = 'btitle';
            bt.textContent = item.title || ('Сборник ' + item.id);
            const bs = document.createElement('div');
            bs.className = 'bsub';
            const prog = item.progress && item.progress.page > 0 ? (' · стр. ' + item.progress.page) : '';
            bs.textContent = (item.author ? item.author + ' · ' : '') + item.pages + ' стр.' + prog;
            meta.append(bt, bs);
            card.append(cov, meta);
            card.addEventListener('click', () => openBook(item));
            shelf.appendChild(card);
            fetchPngUrl(item.cover).then(u => { if (u && active() && !shelf.hidden) cov.src = u; });
        }
    }

    usePcBtn.addEventListener('click', () => {
        if (!pendingConflict) return;
        const c = pendingConflict;
        syncRevs.set(c.book.id, c.serverRev);
        hideConflict();
        current = c.serverPage;
        renderReader(false);
    });
    keepPhoneBtn.addEventListener('click', () => {
        if (!pendingConflict) return;
        const c = pendingConflict;
        syncProgress(c.book, c.clientPage, true, c.serverRev);
    });
    shelfBtn.addEventListener('click', showShelf);
    mSingle.addEventListener('click', () => { mode = 'single'; renderReader(false); });
    mSpread.addEventListener('click', () => { mode = 'spread'; renderReader(false); });
    mWebtoon.addEventListener('click', () => { mode = 'webtoon'; renderReader(false); });
    dirBtn.addEventListener('click', () => { rtl = !rtl; renderReader(false); });
    zOut.addEventListener('click', () => { zoom = Math.max(60, zoom - 20); applyZoom(); });
    zReset.addEventListener('click', () => { zoom = 100; applyZoom(); });
    zIn.addEventListener('click', () => { zoom = Math.min(240, zoom + 20); applyZoom(); });
    chapterSel.addEventListener('change', () => {
        if (!book || !book.chapters) return;
        const ch = book.chapters[Number(chapterSel.value)];
        if (ch) { current = ch.start; renderReader(true); }
    });
    back.addEventListener('click', () => (rtl ? goNext() : goPrev()));
    next.addEventListener('click', () => (rtl ? goPrev() : goNext()));
    stage.addEventListener('click', e => {
        if (!book || mode === 'webtoon') return;
        const leftHalf = e.clientX < window.innerWidth / 2;
        if (rtl ? leftHalf : !leftHalf) goNext(); else goPrev();
    });
    stage.addEventListener('touchstart', e => { if (e.touches.length === 1) touchX = e.touches[0].clientX; }, {passive: true});
    stage.addEventListener('touchend', e => {
        if (touchX === null || mode === 'webtoon' || !e.changedTouches.length) return;
        const dx = e.changedTouches[0].clientX - touchX;
        touchX = null;
        if (Math.abs(dx) < 48) return;
        if (rtl ? dx > 0 : dx < 0) goNext(); else goPrev();
    }, {passive: true});
    window.addEventListener('keydown', e => {
        if (!book || mode === 'webtoon') return;
        if (e.key === 'ArrowLeft') (rtl ? goNext() : goPrev());
        else if (e.key === 'ArrowRight') (rtl ? goPrev() : goNext());
    });

    if (!valid(token)) return end(denied);
    try {
        const pending = request('/pair', 'POST', token);
        token = '';
        const result = await pending;
        if (!result.ok) return end(denied);
        const session = await result.json();
        if (!active() || !valid(session.key) || !Number.isSafeInteger(session.pages) || session.pages < 1 ||
            !Number.isSafeInteger(session.seconds) || session.seconds < 1) return end(denied);
        key = session.key;
        deadline = Date.now() + session.seconds * 1000;
        timer = setTimeout(active, session.seconds * 1000);
        const catalogRes = await request('/books', 'GET', key);
        if (!catalogRes.ok) return end(denied);
        const catalog = await catalogRes.json();
        if (!active() || !catalog || !Array.isArray(catalog.books) || !catalog.books.length) return end(denied);
        books = catalog.books;
        if (books.length === 1) openBook(books[0]);
        else showShelf();
    } catch { end(failed); }
})();
</script>
</body>
</html>)HTML");
}

}  // namespace mma::core
