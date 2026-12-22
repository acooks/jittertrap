/* jittertrap-mcast.js - the Multicast tab: groups with their senders and
 * subscribers, from the server's mcast messages, one each second. */

/* global JT:true */

((my) => {
  'use strict';

  my.mcast = {};

  const formatRate = (bps) => {
    const units = ['bit/s', 'kbit/s', 'Mbit/s', 'Gbit/s'];
    let i = 0;
    /* From 999.5, three digits would be 1.00e+3 */
    while (bps >= 999.5 && i < units.length - 1) {
      bps /= 1000;
      i++;
    }
    return (i && bps < 999.5 ? bps.toPrecision(3) : Math.round(bps)) + ' ' + units[i];
  };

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
   * Turns mcast messages into what the tab shows. Senders come with counts
   * since they were first seen: their rates are from this message and the last.
   */
  const createModel = () => {
    let last = new Map(); /* "group sender" -> bytes */
    let lastTime = 0;

    return (p, now) => {
      const seconds = (now - lastTime) / 1000;
      const current = new Map();

      const groups = p.groups.map((g) => {
        const senders = g.senders.map((s) => {
          const key = g.addr + ' ' + s.addr;
          const more = s.bytes - last.get(key); /* NaN if it's new */
          current.set(key, s.bytes);
          /* Fewer: forgotten and seen again since, or another interface */
          return { ...s, bps: more >= 0 && seconds > 0 ? 8 * more / seconds : null };
        });
        const known = senders.filter((s) => s.bps !== null);
        return {
          ...g,
          senders,
          bps: known.length ? known.reduce((sum, s) => sum + s.bps, 0) : null,
          left_s: g.members.reduce((max, m) => Math.max(max, m.left_s), 0),
        };
      });
      last = current;
      lastTime = now;
      return { ...p, groups };
    };
  };

  /* For the tests */
  my.mcast.internals = { formatRate, formatTime, formatSources, formatQueriers, createModel };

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
      cell(s.addr), cell(s.bps === null ? '' : formatRate(s.bps)),
      cell(s.packets.toLocaleString()),
      cell(s.idle_s > 1 ? formatTime(s.idle_s) + ' ago' : 'now')));

    const members = g.members.map((m) => $('<tr>').append(
      cell(m.addr), cell('IGMPv' + m.version), cell(formatSources(m)),
      cell(formatTime(m.left_s)),
      cell(m.presumed ? 'not heard from lately' : '', 'text-muted').attr('title',
        m.presumed ? 'With IGMPv1 and v2, a host keeps quiet when another ' +
                     'answers the querier. It may also have left.' : null)));

    return $('<div class="row">').append(
      $('<div class="col-lg-5">').append(table(
        g.total_senders ? 'Senders' : 'No senders',
        ['Address', 'Rate', 'Packets', 'Last packet'], senders, g.total_senders)),
      $('<div class="col-lg-7">').append(table(
        g.total_members ? 'Subscribers' : 'No subscribers seen',
        ['Address', 'Version', 'Wants', 'Expires in', ''], members, g.total_members)));
  };

  const rows = new Map(); /* group address -> its rows in the page */
  let nextId = 0;
  let model = createModel();
  let shown = null;

  const fillDetails = (row, g) => {
    const open = row.$toggle.attr('aria-expanded') === 'true';
    row.$details.toggle(open);
    row.$detailsCell.empty();
    if (open) {
      row.$detailsCell.append(details(g));
    }
  };

  const addRow = (addr) => {
    const id = 'mcast-details-' + nextId++;
    const row = {
      $toggle: $('<button type="button" class="btn btn-link btn-sm mcast-toggle">')
        .attr({ 'aria-expanded': 'false', 'aria-controls': id }).text(addr),
      $senders: $('<td>'), $members: $('<td>'), $rate: $('<td>'), $left: $('<td>'),
      $detailsCell: $('<td colspan="5">'),
    };
    row.$main = $('<tr>').append($('<td>').append(row.$toggle),
      row.$senders, row.$members, row.$rate, row.$left);
    row.$details = $('<tr class="mcast-details">').attr('id', id)
      .append(row.$detailsCell).hide();
    row.$toggle.on('click', () => {
      row.$toggle.attr('aria-expanded',
                       row.$toggle.attr('aria-expanded') !== 'true');
      fillDetails(row, shown.groups.find((g) => g.addr === addr));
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
    $('#mcast-count').text(p.total_groups);
    $('#mcast-table').toggle(p.groups.length > 0);
    $('#mcast-none').toggle(p.groups.length === 0);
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
      const isNew = !rows.has(g.addr);
      const row = rows.get(g.addr) || addRow(g.addr);

      if (isNew && $last) {
        $last.after(row.$main, row.$details);
      } else if (isNew) {
        $('#mcast-groups').prepend(row.$main, row.$details);
      }
      $last = row.$details;
      row.$senders.text(g.total_senders);
      row.$members.text(g.total_members);
      row.$rate.text(g.bps === null ? '' : formatRate(g.bps));
      row.$left.text(g.members.length ? formatTime(g.left_s) : '');
      fillDetails(row, g);
    });
  };

  my.mcast.processMsg = (p) => {
    shown = model(p, performance.now());
    if ($('#mcastPanel').hasClass('active')) {
      render();
    }
  };

  /* Another interface: don't take rates from the last one's counts */
  my.mcast.reset = () => {
    model = createModel();
  };

  $(document).ready(() => {
    $('a[data-toggle="tab"][href="#mcastPanel"]').on('shown.bs.tab', () => {
      if (shown) {
        render();
      }
    });
  });
})(JT);
/* End of jittertrap-mcast.js */
