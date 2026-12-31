#!/usr/bin/env python3
"""Inert stand-ins for the Xiaomi's audio tables (drivers/board/sm8850_adsp_*.h), for a phone that has none. Never overwrites."""
import os
D = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'drivers', 'board')
for f, names in (('graph', ['spk']), ('graph_rec', ['rec']), ('voice', ['vrx', 'vtx'])):
    p = os.path.join(D, f'sm8850_adsp_{f}.h')
    if os.path.exists(p):
        continue
    with open(p, 'w') as o:
        o.write('/* Empty stand-ins (giuliac): no subgraph is named. */\n')
        for n in names:
            o.write(f'static const uint32_t adsp_{n}_graph_open[1] = {{ 0 }};\nstatic const uint32_t adsp_{n}_graph_cfg[1] = {{ 0 }};\n'
                    f'static const struct {{ uint32_t subgraph, to, at, words; }} adsp_{n}_graph_parts[1] = {{ {{ 0, 1, 0, 0 }} }};\n')
