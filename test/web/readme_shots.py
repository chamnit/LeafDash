"""README pictures of the web pages, taken against the mock LeafDash.
Output: docs/images/web_*.png.  Run: make -C test readme-web
Needs: pip install playwright && playwright install chromium (CHROME=path to use a local Chrome)."""
import asyncio, os, subprocess, sys, time
from playwright.async_api import async_playwright

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.normpath(os.path.join(HERE, '..', '..', 'docs', 'images'))

async def top_of(pg, sel):
    return await pg.evaluate(f"document.querySelector({sel!r}).getBoundingClientRect().top+scrollY")

async def bottom_of(pg, sel):
    return await pg.evaluate(f"(function(e){{var r=e.getBoundingClientRect();return r.bottom+scrollY}})(document.querySelector({sel!r}))")

async def main():
    os.makedirs(OUT, exist_ok=True)
    srv = subprocess.Popen([sys.executable, os.path.join(HERE, 'mock_server.py'), 'live', '8811'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1)
    try:
        async with async_playwright() as p:
            b = await p.chromium.launch(**({'executable_path': os.environ['CHROME']} if os.environ.get('CHROME') else {}))
            # Laptop: battery + stats, trips table, battery health with a fit line
            pg = await b.new_page(viewport={'width': 1100, 'height': 900})
            await pg.goto('http://127.0.0.1:8811/'); await pg.wait_for_timeout(1500)
            y1 = await bottom_of(pg, '#stats')
            await pg.screenshot(path=os.path.join(OUT, 'web_overview.png'), full_page=True, clip={'x': 110, 'y': 0, 'width': 880, 'height': y1 + 20})
            y0 = await top_of(pg, '.tblbar') - 90
            await pg.screenshot(path=os.path.join(OUT, 'web_trips.png'), full_page=True, clip={'x': 110, 'y': y0, 'width': 880, 'height': 520})
            await pg.select_option('#hY', 'soh'); await pg.select_option('#hX', 'odo'); await pg.check('#hFit'); await pg.select_option('#hC', 'packt'); await pg.wait_for_timeout(400)
            y0 = await top_of(pg, '#hY') - 100
            await pg.screenshot(path=os.path.join(OUT, 'web_health.png'), full_page=True, clip={'x': 110, 'y': y0, 'width': 880, 'height': 450})
            y0 = await top_of(pg, '#effChart') - 90
            await pg.screenshot(path=os.path.join(OUT, 'web_efficiency.png'), full_page=True, clip={'x': 110, 'y': y0, 'width': 880, 'height': 380})
            # Advanced: downloads, backup, import, erase
            await pg.click('#adv summary'); await pg.wait_for_timeout(300)
            y0 = await top_of(pg, '#adv') - 12; y1 = await bottom_of(pg, '#adv')
            await pg.screenshot(path=os.path.join(OUT, 'web_advanced.png'), full_page=True, clip={'x': 110, 'y': y0, 'width': 880, 'height': y1 - y0 + 12})
            # Phone: top of the page, and settings
            ph = await b.new_page(viewport={'width': 390, 'height': 844}, device_scale_factor=2)
            await ph.goto('http://127.0.0.1:8811/'); await ph.wait_for_timeout(1500)
            await ph.screenshot(path=os.path.join(OUT, 'web_phone.png'))
            await ph.goto('http://127.0.0.1:8811/setup'); await ph.wait_for_timeout(1200)
            await ph.screenshot(path=os.path.join(OUT, 'web_settings_phone.png'))
            await b.close()
    finally:
        srv.terminate()
    print('wrote web_*.png in', OUT)

asyncio.run(main())
