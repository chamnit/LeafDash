"""Screenshot the web pages against the mock (phone and laptop widths) and
report page errors. Output: test/build/screens/*.png

Needs: pip install playwright && playwright install chromium
"""
import asyncio, os, subprocess, sys, time
from playwright.async_api import async_playwright

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', 'build', 'screens')

async def main():
    os.makedirs(OUT, exist_ok=True)
    servers = [subprocess.Popen([sys.executable, os.path.join(HERE, 'mock_server.py'), mode, str(port)],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
               for mode, port in (('live', 8801), ('off', 8802))]
    time.sleep(1)
    bad = 0
    try:
        async with async_playwright() as p:
            b = await p.chromium.launch(**({'executable_path': os.environ['CHROME']} if os.environ.get('CHROME') else {}))
            for port, path, name, w in [(8801, '/', 'trips_live_phone', 390), (8802, '/', 'trips_off_phone', 390),
                                        (8801, '/', 'trips_live_laptop', 1280), (8801, '/setup', 'setup_phone', 390)]:
                pg = await b.new_page(viewport={'width': w, 'height': 900}, device_scale_factor=2 if w < 500 else 1)
                errs = []
                pg.on('pageerror', lambda e: errs.append(str(e)))
                await pg.goto(f'http://127.0.0.1:{port}{path}')
                await pg.wait_for_timeout(1500)
                await pg.screenshot(path=os.path.join(OUT, name + '.png'), full_page=True)
                print(f'{name}: {"OK" if not errs else "ERRORS " + "; ".join(errs)}')
                bad += len(errs)
            await b.close()
    finally:
        for s in servers: s.terminate()
    print('screenshots in', os.path.normpath(OUT))
    sys.exit(1 if bad else 0)

asyncio.run(main())
