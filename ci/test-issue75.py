#!/usr/bin/env python3
"""Replay the two issue 75 reconstructions with a disposable Linux host."""
import argparse
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
CASES = ROOT / 'testdata/host/issue75'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def verify(case, path):
    result = json.loads(path.read_text())
    require(result['status'] == 'complete', 'No complete route')
    route = result['candidates'][0]
    require(route['finalSafety'] == 'pass', 'Failed final validation')
    cfg = case['configuration']
    start = cfg['StartDate'] + 'T' + cfg['StartTime'] + 'Z'
    require(route['departure'] == start, 'Wrong departure')
    track = route['route']
    for p, ref in zip([track[0], track[-1]], case['positions']):
        for coord in ('Latitude', 'Longitude'):
            require(abs(p[coord.lower()+'Degrees'] - float(ref[coord])) < .0001,
                    'Wrong endpoint')
    elapsed = (dt.datetime.fromisoformat(track[-1]['timeUtc'].replace('Z', '+00:00')) -
               dt.datetime.fromisoformat(start.replace('Z', '+00:00'))).total_seconds()
    require(0 < elapsed == route['elapsed'] <= case['maxPassageSeconds'],
            f'Passage time regression ({elapsed} seconds)')
    items = {i['code']: i.get('detail', '') for i in route['diagnostics']['items']}
    if cfg['AllowSpatialWindFallback'] == '1':
        require('Re-entered GRIB wind coverage' in items.get('usage.climatology_wind_gap', ''),
                'Expected climatology followed by GRIB')
    else:
        # These particular fixtures lie well clear of the date line.
        points = [(p['longitudeDegrees'], p['latitudeDegrees']) for p in track]
        def side(a, b, c):
            return (b[0]-a[0])*(c[1]-a[1]) - (b[1]-a[1])*(c[0]-a[0])
        for i, (a, b) in enumerate(zip(points, points[1:])):
            for j in range(i+2, len(points)-1):
                c, d = points[j:j+2]
                require(not (side(a,b,c)*side(a,b,d) < -1e-16 and
                             side(c,d,a)*side(c,d,b) < -1e-16),
                        f'Crossing between legs {i+1} and {j+1}')
    print(cfg['Start'], 'to', cfg['End'], route['selectedEngine'], elapsed, 's')


def replay(args, case, out):
    grib = args.forecasts / case['grib']
    require(hashlib.sha256(grib.read_bytes()).hexdigest() == case['sha256'],
            'Forecast does not match the archived reconstruction')
    out.mkdir(parents=True, exist_ok=False)
    home = out / 'home'
    shutil.copytree(args.profile, home, ignore=shutil.ignore_patterns('opencpn-ipc', 'opencpn.log*'))
    plugins = home / '.local/lib/opencpn'
    shutil.copyfile(args.plugin, plugins / 'libweather_routing_pi.so')
    shutil.copyfile(args.xgrib / 'lib/opencpn/libxgrib_pi.so', plugins / 'libxgrib_pi.so')
    data = args.xgrib / 'share/opencpn/plugins/xgrib_pi'
    (home / '.local/share/opencpn/plugins/xgrib_pi').symlink_to(data)
    config = home / '.opencpn/opencpn.conf'
    settings = config.read_text().replace('[PlugIns/libgrib_pi.so]\nbEnabled=1',
                                           '[PlugIns/libgrib_pi.so]\nbEnabled=0')
    settings = settings.replace('[PlugIns/WeatherRouting]', '[PlugIns/WeatherRouting]\n'
                                'UseReadOnlyGribForecast=1\nReadOnlyGribForecastAutomatic=1')
    config.write_text(settings + '\n[PlugIns/libxgrib_pi.so]\nbEnabled=1\n'
                      '[PlugIns/libclimatology_pi.so]\nbEnabled=1\n')
    private = home / '.opencpn/plugins/weather_routing'
    cfg = case['configuration'].copy()
    if args.engine:
        cfg['RoutingEngine'] = args.engine
    boat = ET.parse(ROOT / 'data/boats' / cfg['Boat'])
    for polar in boat.findall('Polar'):
        polar.set('FileName', str(ROOT / 'data/polars' / polar.get('FileName')))
    boat.write(out / 'Boat.xml', encoding='utf-8', xml_declaration=True)
    cfg['Boat'] = str(out / 'Boat.xml')
    xml = ET.Element('OpenCPNWeatherRoutingConfiguration', version='1.13')
    for p in case['positions']:
        ET.SubElement(xml, 'Position', p)
    ET.SubElement(xml, 'Configuration', cfg)
    ET.ElementTree(xml).write(private / 'WeatherRoutingConfiguration.xml', encoding='utf-8',
                              xml_declaration=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith('WR_')}
    env.pop('WAYLAND_DISPLAY', None)
    env.update(HOME=str(home), XDG_CONFIG_HOME=str(home/'.config'), XDG_CACHE_HOME=str(home/'.cache'),
               XDG_DATA_HOME=str(home/'.local/share'), XDG_DATA_DIRS='/usr/local/share:/usr/share',
               NO_AT_BRIDGE='1', GDK_BACKEND='x11', TZ='UTC', LC_ALL='C', XGRIB_PLUGIN_DATA_DIR=str(data),
               WR_HEADLESS_OUTPUT=str(out/'result.json'), WR_HEADLESS_GRIB_FILE=str(grib),
               WR_HEADLESS_NO_EXIT='1', WR_HEADLESS_DATA_DIR=str(private), WR_HEADLESS_ROUTE_TEST='single',
               WR_HEADLESS_MATCH=cfg['Start'], WR_HEADLESS_CHART_SAFETY_USE='0',
               WR_HEADLESS_CHART_SAFETY_ENFORCE='0')
    display = runpy.run_path(str(ROOT / 'ci/test-installed-host.py'))['display']
    with display(env, out) as gui, (out/'stdout').open('w') as log:
        subprocess.run(['dbus-run-session', '--', 'opencpn', '--no_opengl'], env=gui, cwd=home, stdout=log,
                       stderr=subprocess.STDOUT, check=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--case', choices=[f.stem for f in CASES.glob('*.json')])
    parser.add_argument('--engine', choices=['auto', 'quick2', 'combination'])
    parser.add_argument('--unique', action='store_true')
    parser.add_argument('--check-only', action='store_true')
    for key in ('forecasts', 'profile', 'plugin', 'xgrib'):
        parser.add_argument('--'+key, type=lambda value: Path(value).resolve())
    args = parser.parse_args()
    if not args.check_only and not all([args.forecasts, args.profile, args.plugin, args.xgrib]):
        parser.error('Replay requires --forecasts --profile --plugin --xgrib')
    if args.unique:
        args.output.mkdir(parents=True, exist_ok=True)
        args.output = Path(tempfile.mkdtemp(dir=args.output))
        print('Host results', args.output)
    for fixture in sorted(CASES.glob('*.json')):
        if not args.case or args.case == fixture.stem:
            case = json.loads(fixture.read_text())
            out = args.output.resolve() / fixture.stem
            if not args.check_only:
                replay(args, case, out)
            verify(case, out/'result.json')
