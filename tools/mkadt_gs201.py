#!/usr/bin/env python3
"""mkadt_gs201: the ADT nodes of the gs201 (Pixel 7 Pro, "cheetah") drivers, added after mkadt.build() like mkadt.add_wdt_node / add_chg_node
(build() itself may not grow, tools/lint-size). Every node is gated on its own board.json / soc.json block, so bluejay and sweet trees stay
byte-identical; bluejay has none of these blocks.

  /sweet-wdt-keepalive  xnu patch 0408 (cheetah watchdog keepalive): board.json wdt_pet; base = soc.json watchdog_bases[0] (CL0), 0x100 bytes
  /sweet-battery        xnu patch 0416 (MAX77759 fuel gauge + charger): board.json battery block
  /sweet-tcm            xnu patch 0412 (Synaptics TouchComm touchscreen): board.json tcm_* keys
  /sweet-pwrkey         xnu patch 0415 (power key over ACPM): soc.json acpm.pwrkey + mbox_size, layout_verified == 1

The watchdog node is named sweet-wdt-keepalive (not sweet-wdt): main's /sweet-wdt is the gs101 cluster-0 re-arm driver of patch 0278.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from tools import boards  # noqa: E402
from tools.mkadt import cstr, node, u32, u64  # noqa: E402


def _phandles(n):
    out = [struct.unpack('<I', v[:4])[0] for k, _, v in n.props if k == 'AAPL,phandle']
    for c in n.children:
        out += _phandles(c)
    return out


def gs201_nodes(board, qemu=False):
    """The (name, props) of every gs201 node this board's tables ask for, without phandles; [] for bluejay / sweet."""
    config = boards.BOARDS[board]
    if qemu:
        return []
    out = []
    if config.get('wdt_pet') and 'watchdog_bases' in config:
        out.append(('sweet-wdt-keepalive', [('compatible', cstr('google,gs201-wdt-keepalive')),
                                             ('reg', u64(config['watchdog_bases'][0], 0x100))]))
    bat = config.get('battery')
    if bat:
        out.append(('sweet-battery', [
            ('compatible', cstr('maxim,max77759-hsi2c')),
            ('reg', u64(boards._num(bat['i2c_base']), boards._num(bat['i2c_size']))),
            ('i2c-addr', u64(*[boards._num(bat[k]) for k in ('fg_addr', 'chg_addr', 'pmic_addr', 'pmic_id')])),
            ('rsense', u64(boards._num(bat['rsense_10uohm']))),
        ]))
    if 'tcm_spi' in config:
        keys = ('spi', 'usi_mode', 'clk_mux', 'clk_div', 'spi_pins', 'misc', 'pin_cs', 'pin_reset', 'pin_irq', 'pin_sel')
        out.append(('sweet-tcm', [('compatible', cstr('synaptics,tcm-spi'))] +
                    [(k.replace('_', '-'), u64(*config['tcm_' + k])) for k in keys]))
    acpm = config.get('acpm') if isinstance(config.get('acpm'), dict) else None
    if acpm and 'pwrkey' in acpm and 'mbox_size' in acpm and acpm.get('layout_verified') == 1:
        n = boards._num
        out.append(('sweet-pwrkey', [
            ('compatible', cstr('samsung,s2mpg12-acpm-pwrkey')),
            ('acpm-mbox', u64(n(acpm['mbox_base']), n(acpm['mbox_size']))),
            ('acpm-sram', u64(n(acpm['sram_base']), n(acpm['sram_size']))),
            ('acpm-chan', u64(*[n(acpm[k]) for k in ('initdata_off', 'ch_id', 'speedy_ch', 'pmic_addr', 'intgr1', 'intcr0', 'desc_stride')])),
            ('status', u64(n(acpm['pwrkey']['reg']), n(acpm['pwrkey']['bit']))),
        ]))
    return out


def add_gs201_nodes(root, board, qemu=False):
    """Append the gs201 nodes to the tree root; each gets the tree's largest phandle + 1. Returns the added nodes."""
    added = []
    for name, props in gs201_nodes(board, qemu):
        nd = node(name, [('AAPL,phandle', u32(max(_phandles(root) or [0]) + 1))] + props)
        root.children.append(nd)
        added.append(nd)
    return added


def product_required(board, qemu, d22ap_path, allow_no_product):
    """A gs201 phone ADT without /product makes SpringBoard abort in a loop (observed on cheetah 2026-11-18, device/google/cheetah/docs/SESSION-2026-11-18.md
    section 4): refuse unless --allow-no-product. gs101 / sweet keep main's behaviour (no check)."""
    if qemu or allow_no_product or boards._DEVICES[board][2]['soc'] != 'google/gs201' or os.path.exists(d22ap_path):
        return None
    return (f'{d22ap_path} missing: without /product SpringBoard aborts in a loop and the screen stays black '
            '(device/google/cheetah/docs/SESSION-2026-11-18.md section 4). Extract it (docs/REQUIREMENTS.md) or pass --allow-no-product.')
