#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
板子接口冒烟测试：逐个真实请求 /api/*，不猜“看起来对不对”。

用法：
    python tools/accept_api.py --host 192.168.1.117 --user YOUR_USER --password YOUR_PASS
    # 也可用环境变量：ESP32_HOST / ESP32_USER / ESP32_PASS

注意：host 写 IP 或 jaden_esp32.local。不测 /api/reset（会重启板子）。
"""
import argparse
import base64
import json
import os
import sys
import urllib.error
import urllib.request


def make_req(host, auth):
    def req(path, data=None, method=None, timeout=10):
        url = 'http://%s%s' % (host, path)
        r = urllib.request.Request(url, data=data, method=method)
        r.add_header('Authorization', auth)
        r.add_header('Cache-Control', 'no-store')
        try:
            with urllib.request.urlopen(r, timeout=timeout) as x:
                raw = x.read()
                try:
                    return x.status, json.loads(raw.decode())
                except Exception:
                    return x.status, {'_bytes': len(raw)}
        except urllib.error.HTTPError as e:
            return e.code, {}
        except Exception as e:
            return None, {'_err': str(e)[:50]}
    return req


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--host', default=os.environ.get('ESP32_HOST', '192.168.1.117'))
    ap.add_argument('--user', default=os.environ.get('ESP32_USER', 'admin'))
    ap.add_argument('--password', default=os.environ.get('ESP32_PASS', 'change-me'))
    a = ap.parse_args()

    auth = 'Basic ' + base64.b64encode(('%s:%s' % (a.user, a.password)).encode()).decode()
    req = make_req(a.host, auth)
    rows = []

    def chk(name, ok, detail=''):
        rows.append(ok)
        print('  %-6s %-26s %s' % ('PASS' if ok else 'FAIL', name, detail))

    print('=' * 62)
    print(' 目标 %s（用户 %s）' % (a.host, a.user))
    print('=' * 62)

    code, j = req('/api/status')
    chk('status', code == 200 and j.get('ok') == 1,
        'w=%s h=%s 页 %s/%s up=%ss' % (j.get('w'), j.get('h'),
                                     j.get('currentPage'), j.get('totalPages'), j.get('up')))
    if code != 200:
        print('\n  板子连不上或账号密码不对，后面的测试跳过。')
        return 1

    code, j = req('/api/touch')
    chk('touch', code == 200 and 'penirq' in j, 'penirq=%s' % j.get('penirq'))

    code, j = req('/api/sdlist')
    chk('sdlist', code == 200 and j.get('ok') == 1, '文件数 %s' % len(j.get('files', [])))

    body = json.dumps({'text': '接口自检 OK', 'color': '#00ff88', 'size': 24,
                       'scroll': 0, 'speed': 2}).encode()
    code, j = req('/api/text', data=body, method='POST')
    chk('text', code == 200 and j.get('ok') == 1, str(j)[:40])

    for p in ('/api/page/next', '/api/page/prev'):
        code, j = req(p, data=b'{}', method='POST')
        chk(p.split('/')[-1], code == 200 and j.get('ok') == 1, str(j)[:30])

    code, j = req('/api/page/goto', data=b'{"page":0}', method='POST')
    chk('goto 0', code == 200 and j.get('ok') == 1, str(j)[:30])

    body = json.dumps({'r': 0, 'g': 120, 'b': 40, 'bright': 60, 'mode': 'breath'}).encode()
    code, j = req('/api/rgb', data=body, method='POST')
    chk('rgb', code == 200 and j.get('ok') == 1, str(j)[:30])

    code, j = req('/api/clear', data=b'{}', method='POST')
    chk('clear', code == 200 and j.get('ok') == 1, str(j)[:30])

    code, _ = req('/')
    chk('后台页面', code == 200, 'HTTP %s' % code)

    code, _ = req('/favicon.ico')
    chk('favicon', code == 204, 'HTTP %s' % code)

    noauth = make_req(a.host, '')
    code, _ = noauth('/api/status')
    chk('无凭据被拒', code == 401, 'HTTP %s' % code)

    fail = rows.count(False)
    print('\n结果：%d 项通过，%d 项失败' % (len(rows) - fail, fail))
    return 0 if fail == 0 else 2


if __name__ == '__main__':
    sys.exit(main())
