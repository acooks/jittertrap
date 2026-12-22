/* jittertrap-mcast.js - the Multicast view: groups with their senders and
 * subscribers, from the server's mcast messages, one each second. */

/* global JT:true */
/* global d3 */

((my) => {
  'use strict';

  my.mcast = {};

  /* Those often seen on any network */
  const GROUP_NAMES = {
    '224.0.0.251': 'mDNS',
    '224.0.0.252': 'LLMNR',
    '224.0.1.1': 'NTP',
    '224.0.1.129': 'PTP',
    '224.2.127.254': 'SAP',
    '239.255.255.250': 'SSDP',
    '239.255.255.255': 'SAP',
  };

  /* As in Top Talkers */
  const formatBitrate = (bps) => d3.format('.2s')(bps) + 'bps';

  /* The only one's address, or how many there are. Not all are in the list. */
  const formatHosts = (list, total) =>
    total === 0 ? 'none' :
    total === 1 && list.length ? list[0].addr :
    total + (total === 1 ? ' host' : ' hosts');

  const formatTime = (s) =>
    s < 60 ? s + ' s' : Math.floor(s / 60) + ' min' + (s % 60 ? ' ' + s % 60 + ' s' : '');

  /* What a subscriber wants to receive */
  const formatSources = (m) => {
    const list = m.sources.join(', ') + (m.more_sources ? ' and more' : '');
    if (m.exclude) {
      return list ? 'any sender except ' + list : 'any sender';
    }
    return 'only from ' + list;
  };

  const formatQueriers = (queriers) => {
    if (!queriers.length) {
      return 'none seen';
    }
    /* The one in charge first */
    return [...queriers].sort((a, b) => b.in_charge - a.in_charge).map((q) => {
      const every = q.interval_s || q.seen_gap_s;
      return q.addr + ' (IGMPv' + q.version +
             (every ? ', asks every ' + formatTime(every) : '') +
             (queriers.length > 1 && q.in_charge ? ', in charge' : '') + ')';
    }).join('; ');
  };

  /**
   * Turns mcast messages into what the view shows. They have counts since each
   * group and sender was first seen: the rates are from this message and the
   * last, by the server's clock, as messages can be held up on the way.
   */
  const createModel = () => {
    let last = new Map(); /* "group" or "group sender" -> bytes */
    let lastTime = 0;
    let since = 0;

    return (p) => {
      if (p.since_ms !== since) {
        last.clear(); /* another capture: counts start again */
        since = p.since_ms;
      }
      const seconds = (p.time_ms - lastTime) / 1000;
      const current = new Map();
      const rate = (key, bytes) => {
        const more = bytes - last.get(key); /* NaN if it's new */
        current.set(key, bytes);
        /* Fewer: forgotten and seen again since */
        return more >= 0 && seconds > 0 ? 8 * more / seconds : null;
      };

      const groups = p.groups.map((g) => ({
        ...g,
        bps: g.total_senders ? rate(g.addr, g.bytes) : null,
        senders: g.senders.map((s) => ({ ...s, bps: rate(g.addr + ' ' + s.addr, s.bytes) })),
      }));
      last = current;
      lastTime = p.time_ms;
      return { ...p, groups };
    };
  };

  /* For the tests */
  my.mcast.internals = { formatTime, formatHosts, formatSources, formatQueriers, createModel };

  /* All text is set as text, never parsed as HTML */
  const cell = (text, className) => $('<td>').text(text).addClass(className || '');

  const table = (caption, headings, rows, total) => {
    const $t = $('<table class="table table-sm mb-2">')
      .append($('<caption class="mcast-caption">').text(caption));
    if (rows.length) {
      $t.append($('<thead>').append($('<tr>').append(
        headings.map((h) => $('<th scope="col">').text(h)))));
    }
    $t.append($('<tbody>').append(rows));
    if (total > rows.length) {
      $t.append($('<tfoot>').append($('<tr>').append(
        cell('and ' + (total - rows.length) + ' more', 'text-muted')
          .attr('colspan', headings.length))));
    }
    return $t;
  };

  const details = (g) => {
    const senders = g.senders.map((s) => $('<tr>').append(
      cell(s.addr), cell(s.bps === null ? '' : formatBitrate(s.bps)),
      cell(s.packets.toLocaleString()),
      cell(s.idle_s > 1 ? formatTime(s.idle_s) + ' ago' : 'now')));

    const members = g.members.map((m) => $('<tr>').append(
      cell(m.addr), cell('IGMPv' + m.version), cell(formatSources(m), 'mcast-wants'),
      cell(formatTime(m.left_s)),
      cell(m.presumed ? 'not heard from lately' : '', 'text-muted').attr('title',
        m.presumed ? 'With IGMPv1 and v2, a host keeps quiet when another ' +
                     'answers the querier. It may also have left.' : null)));

    return $('<div class="mcast-lists">').append(
      table(g.total_senders ? 'Senders' : 'No senders seen',
            ['Address', 'Rate', 'Packets', 'Last packet'], senders, g.total_senders),
      table(g.total_members ? 'Subscribers' : 'No subscribers seen',
            ['Address', 'Version', 'Wants', 'Expires in', ''], members, g.total_members));
  };

  const rows = new Map(); /* group address -> its rows in the page */
  let nextId = 0;
  const model = createModel();
  let shown = null; /* the last message, or when paused the one from before */

  const isOpen = (row) => row.$toggle.attr('aria-expanded') === 'true';

  const fillDetails = (row, g) => row.$detailsCell.empty().append(details(g));

  /* Most don't change from one message to the next */
  const setText = ($cell, text) => {
    if ($cell.text() !== String(text)) {
      $cell.text(text);
    }
  };

  const addRow = (addr) => {
    const id = 'mcast-details-' + nextId++;
    const row = {
      $toggle: $('<button type="button" class="btn btn-link btn-sm mcast-toggle">')
        .attr({ 'aria-expanded': 'false', 'aria-controls': id }).text(addr),
      $senders: $('<td>'), $members: $('<td>'), $rate: $('<td class="text-right">'),
      $detailsCell: $('<td colspan="4">'),
    };
    row.$main = $('<tr>').append(
      $('<td>').append(row.$toggle,
                       $('<span class="mcast-name text-muted">').text(GROUP_NAMES[addr] || '')),
      row.$senders, row.$members, row.$rate);
    row.$details = $('<tr class="mcast-details">').attr('id', id)
      .append(row.$detailsCell).hide();
    row.$toggle.on('click', () => {
      const open = !isOpen(row);
      row.$toggle.attr('aria-expanded', open);
      row.$details.toggle(open);
      if (open) {
        fillDetails(row, shown.groups.find((g) => g.addr === addr));
      }
    });
    rows.set(addr, row);
    return row;
  };

  /* Rows stay the same elements from one message to the next, so that a click
   * or the keyboard focus isn't lost */
  const render = () => {
    const p = shown;
    const addrs = new Set(p.groups.map((g) => g.addr));
    let $last = null;

    $('#mcast-off').toggle(!p.capturing);
    $('#mcast-on').toggle(p.capturing);
    $('#mcast-querier').text(formatQueriers(p.queriers));
    $('#mcast-table').toggle(p.groups.length > 0);
    $('#mcast-none').toggle(p.groups.length === 0);
    $('#mcast-incomplete').toggle(p.incomplete);
    $('#mcast-more').toggle(p.total_groups > p.groups.length)
      .text('and ' + (p.total_groups - p.groups.length) + ' more groups');

    for (const [addr, row] of rows) {
      if (!addrs.has(addr)) {
        row.$main.remove();
        row.$details.remove();
        rows.delete(addr);
      }
    }
    /* The message has them in order of address */
    p.groups.forEach((g) => {
      let row = rows.get(g.addr);
      if (!row) {
        row = addRow(g.addr);
        if ($last) {
          $last.after(row.$main, row.$details);
        } else {
          $('#mcast-groups').prepend(row.$main, row.$details);
        }
      }
      $last = row.$details;
      setText(row.$senders, formatHosts(g.senders, g.total_senders));
      setText(row.$members, formatHosts(g.members, g.total_members));
      setText(row.$rate, g.bps === null ? '' : formatBitrate(g.bps));
      if (isOpen(row)) {
        fillDetails(row, g);
      }
    });
  };

  const isVisible = (id) => $(id).is(':visible');

  my.mcast.processMsg = (p) => {
    const next = model(p);
    /* When paused too, another interface's groups can't stay */
    if (shown && my.charts.isPaused() && next.since_ms === shown.since_ms) {
      return;
    }
    shown = next;
    if (isVisible('#mcastPanel')) {
      render();
    }
  };

  /* When what is visible may have changed */
  const refresh = () => {
    if (shown && isVisible('#mcastPanel')) {
      render();
    }
    /* The interval is that of the charts: of no use when only this is shown */
    $('#chopts_chartPeriod').prop('disabled', isVisible('#mcastPanel') &&
      !isVisible('#tputPanel') && !isVisible('#toptalkPanel'));
  };

  $(document).ready(() => {
    refresh(); /* Firefox keeps controls disabled when it reloads a page */
    $(document).on('shown.bs.tab', refresh);
    $(window).on('resize', refresh); /* on wide screens all are visible */
  });
})(JT);
/* End of jittertrap-mcast.js */
