/* jittertrap-mcast.js - the Multicast view: which senders' streams go to which
 * groups, and whether anyone receives them, from the server's mcast messages,
 * one each second. */

/* global JT:true */
/* global d3 */

((my) => {
  'use strict';

  my.mcast = {};

  /* Seen on almost any network: named below the diagram, not drawn in it */
  const COMMON_GROUPS = {
    '224.0.0.251': 'mDNS',
    '224.0.0.252': 'LLMNR',
    '239.255.255.250': 'SSDP',
  };

  /* How much is drawn, until asked for more */
  const MAX_GROUPS = 12;
  const MAX_SENDERS = 5; /* of a group */

  /* Rates are null when unknown. This one is as in Top Talkers. */
  const formatBitrate = (bps) => bps === null ? '' : d3.format('.2s')(bps) + 'bps';

  /* d3 would make 0.5 "500m" */
  const formatPacketRate = (pps) => pps === null ? ''
    : (pps < 1000 ? Math.round(pps) : d3.format('.2s')(pps)) + ' pps';

  const formatTime = (s) =>
    s < 60 ? s + ' s' : Math.floor(s / 60) + ' min' + (s % 60 ? ' ' + s % 60 + ' s' : '');

  /* The only one's address, or how many there are. Not all are in the list. */
  const formatHosts = (list, total) =>
    total === 1 && list.length ? list[0].addr : total + (total === 1 ? ' host' : ' hosts');

  const NO_SENDER = 'no sender seen';
  const NO_MEMBERS = 'no subscribers seen';
  const OTHER_SENDERS = 'want other senders'; /* an IGMPv3 feature */

  const OVERDUE = "didn't answer";
  const formatOverdue = (n) => `${n} ${OVERDUE} the querier`;

  /* Without subscribers: whether they left, or their subscriptions ran out */
  const formatNoMembers = (g) => g.ran_out_s
    ? 'last subscription ran out ' + formatTime(g.ran_out_s) + ' ago' : NO_MEMBERS;

  /* What can make subscriptions run out, for all groups */
  const formatQuerierProblems = (p) => [
    ...(p.no_querier ? ['No router or switch was seen asking who is subscribed. Where switches snoop IGMP, ' +
      'subscriptions run out after a few minutes, and streams stop.'] : []),
    ...(p.several_queriers ? ['Several queriers go on asking. Only one should: ' +
      'they may not hear each other.'] : []),
    ...(p.rare_gap_s ? ['The querier asks only every ' + formatTime(p.rare_gap_s) +
      ', but subscriptions last ' + formatTime(p.lifetime_s) + ' without an answer: ' +
      (p.rare_gap_s >= p.lifetime_s ? 'they run out in between.' : 'one lost message can end them.')] : []),
  ];

  /* Whether it has subscribers, but none that want what is sent */
  const isFiltered = (g) => g.total_members > 0 && g.total_senders > 0 &&
    g.senders.length === g.total_senders && g.senders.every((s) => s.unwanted);
  /* It's listed to tell that its subscriptions ran out: others matter more */
  const isOver = (g) => !g.total_senders && !g.total_members;
  const hasProblem = (g) => !isOver(g) &&
    (!g.total_senders || !g.total_members || g.overdue > 0 || isFiltered(g));

  /* What is wrong with the subscribers there are */
  const memberProblems = (g) => [...(isFiltered(g) ? [OTHER_SENDERS] : []),
    ...(g.overdue ? [formatOverdue(g.overdue)] : [])].join(', ');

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
    let last = new Map(); /* "group" or "group sender" -> counts */
    let lastTime = 0;
    let since = 0;

    return (p) => {
      if (p.since_ms !== since) {
        last.clear(); /* another capture: counts start again */
        since = p.since_ms;
      }
      const seconds = (p.time_ms - lastTime) / 1000;
      const current = new Map();
      const rates = (key, { bytes, packets }) => {
        const before = last.get(key);
        current.set(key, { bytes, packets });
        /* Fewer: forgotten and seen again since */
        if (!before || bytes < before.bytes || seconds <= 0) {
          return { bps: null, pps: null };
        }
        return { bps: 8 * (bytes - before.bytes) / seconds,
                 pps: (packets - before.packets) / seconds };
      };

      const groups = p.groups.map((g) => ({
        ...g,
        ...rates(g.addr, g),
        ...(g.total_senders ? {} : { bps: null, pps: null }), /* not 0 */
        senders: g.senders.map((s) => ({ ...s, ...rates(g.addr + ' ' + s.addr, s) })),
      }));
      last = current;
      lastTime = p.time_ms;
      return { ...p, groups };
    };
  };

  /**
   * Chooses which groups to draw if there are too many: those with a problem,
   * and the busiest, each at least half if there are enough of them. It sticks
   * to its choice while the rates vary a bit, or groups would come and go each
   * second. The selected group is always one.
   */
  const createChooser = () => {
    let chosen = new Set();

    const rank = (g) => (g.bps || 0) * (chosen.has(g.addr) ? 2 : 1) + chosen.has(g.addr);

    return (groups, max, selected) => {
      const ranked = (list) => list.sort((a, b) =>
        (b.addr === selected) - (a.addr === selected) || rank(b) - rank(a));
      const problems = ranked(groups.filter(hasProblem));
      const busiest = ranked(groups.filter((g) => !hasProblem(g) && !isOver(g)));
      const ended = ranked(groups.filter(isOver));
      const n = Math.min(problems.length, Math.max(max / 2, max - busiest.length));

      const all = [...problems.slice(0, n), ...busiest.slice(0, max - n), ...ended]
        .map((g) => g.addr);

      /* The selected one too if it has ended */
      chosen = new Set([...all.filter((addr) => addr === selected),
        ...all.filter((addr) => addr !== selected)].slice(0, max));
      return groups.filter((g) => chosen.has(g.addr));
    };
  };

  const addrValue = (addr) => addr.split('.').reduce((v, byte) => v * 256 + Number(byte), 0);

  /* Logarithmic, or one big stream makes the others invisible: 5 px more for
   * each factor of 10, from 10 kbps */
  const thickness = (bps) => Math.max(2, 3 + 5 * (Math.log10(Math.max(bps || 0, 1)) - 4));

  /**
   * Where everything goes in a diagram of the given width. The order is by
   * address, never by rate, so that nothing moves from second to second.
   */
  const layout = (groups, width) => {
    const x = { sender: 190, subscriber: width - 260 };
    x.group = Math.round(x.sender + (x.subscriber - x.sender) * 0.57);

    const rows = groups.map((g) => {
      /* Those that sent most in all, as rates vary too much */
      const most = [...g.senders].sort((a, b) => b.bytes - a.bytes);
      const streams = most.slice(0, MAX_SENDERS)
        .sort((a, b) => addrValue(a.addr) - addrValue(b.addr))
        .map((s) => ({ key: s.addr, label: s.addr, bps: s.bps, unwanted: s.unwanted }));
      /* Without a sender, or with none in the message: after all addresses */
      const first = streams.length ? addrValue(streams[0].key) : 2 ** 32;
      const rest = g.total_senders - streams.length;
      if (rest > 0) {
        /* Rounded: it's the small difference of big numbers */
        const bps = g.bps === null ? null
          : Math.max(0, Math.round(streams.reduce((left, s) => left - s.bps, g.bps)));
        /* Those not in the message may be wanted */
        const unwanted = !g.total_members || (g.senders.length === g.total_senders &&
          most.slice(MAX_SENDERS).every((s) => s.unwanted));
        streams.push({ key: 'rest of ' + g.addr, bps, unwanted,
                       label: streams.length ? rest + ' more' : formatHosts([], rest) });
      }
      streams.sort((a, b) => a.unwanted - b.unwanted); /* what is received on top */
      return { g, streams, first };
    });
    /* A sender's groups together, those it shares with others last, and those
     * without a sender at the end */
    rows.sort((a, b) => a.first - b.first || !a.streams.length - !b.streams.length ||
              a.streams.length - b.streams.length || addrValue(a.g.addr) - addrValue(b.g.addr));

    const senders = new Map();
    let y = 48; /* below the headings */
    for (const row of rows) {
      row.y = y;
      let at = y;
      for (const s of row.streams) {
        s.h = thickness(s.bps);
        s.y = at;
        at += s.h;
        const node = senders.get(s.key) ||
          { key: s.key, label: s.label, wanted: s.y, h: 0, bps: null, groups: [] };
        s.from = node.h;
        node.h += s.h;
        node.bps = s.bps === null ? node.bps : (node.bps || 0) + s.bps;
        node.groups.push(row.g.addr);
        senders.set(s.key, node);
      }
      row.h = Math.max(at - y, 8);
      /* What goes on to the subscribers */
      row.received = row.streams.reduce((sum, s) => sum + (s.unwanted ? 0 : s.h), 0);
      y += row.h + 34;
    }
    /* As near to their first group as the labels allow */
    let free = 0;
    for (const node of senders.values()) {
      node.y = Math.max(node.wanted, free);
      free = node.y + Math.max(node.h, 6) + 14;
    }
    for (const row of rows) {
      for (const s of row.streams) {
        s.from += senders.get(s.key).y;
      }
    }
    return { x, rows, senders: [...senders.values()], height: Math.max(y - 22, free) };
  };

  /* For the tests */
  my.mcast.internals = { formatTime, formatHosts, formatPacketRate, formatSources,
    formatQueriers, formatNoMembers, formatQuerierProblems, memberProblems, createModel, createChooser, layout, thickness };

  let selected = null; /* a group's address */
  let showAll = false;
  let shown = null; /* the last message, or when paused the one from before */
  const model = createModel();
  const choose = createChooser();

  const select = (addr) => {
    selected = selected === addr ? null : addr;
    render();
  };

  const NODE = 8; /* width of the bars */

  const ribbon = (x0, y0, x1, y1, h) =>
    d3.area().curve(d3.curveBumpX).x((p) => p[0]).y0((p) => p[1]).y1((p) => p[1] + h)([[x0, y0], [x1, y1]]);

  /* One element of each kind in parent, for each of the data */
  const join = (parent, tag, className, data, key) =>
    parent.selectAll(tag + '.' + className.split(' ').pop()).data(data, key)
      .join(tag).attr('class', className);

  /* Its data as its text. Only if it's new, or text that the user has selected
   * would be deselected each second. */
  const write = (selection) => selection.each(function (text) {
    if (this.textContent !== text) {
      this.textContent = text;
    }
  });

  const groupButtons = (parent, groups, className) =>
    join(d3.select(parent), 'button', className, groups, (g) => g.addr).order()
      .attr('type', 'button')
      .attr('aria-pressed', (g) => g.addr === selected)
      .on('click', (event, g) => select(g.addr));

  /* Elements stay the same ones from second to second (by their keys), so that
   * a click or the keyboard focus isn't lost */
  const drawDiagram = (groups, width) => {
    const { x, rows, senders, height } = layout(groups, width);
    const svg = d3.select('#mcast-diagram').attr('width', width).attr('height', height);
    const isDrawn = groups.some((g) => g.addr === selected);
    const isFaded = (addrs) => isDrawn && !addrs.includes(selected);

    svg.select('.mcast-head-senders').attr('x', x.sender + NODE);
    svg.select('.mcast-head-groups').attr('x', x.group);
    svg.select('.mcast-head-subscribers').attr('x', x.subscriber);

    const row = svg.selectAll('g.mcast-group').data(rows, (r) => r.g.addr).join((enter) => {
      const g = enter.append('g').attr('class', 'mcast-group')
        .attr('tabindex', 0).attr('role', 'button')
        .on('click', (event, r) => select(r.g.addr))
        .on('keydown', (event, r) => {
          if (event.key === 'Enter' || event.key === ' ') {
            event.preventDefault();
            select(r.g.addr);
          }
        });
      g.append('rect').attr('class', 'mcast-hit');
      return g;
    }).order();
    row.classed('mcast-faded', (r) => isFaded([r.g.addr]))
      .classed('mcast-selected', (r) => r.g.addr === selected)
      .classed('mcast-unwanted', (r) => r.g.total_senders && !r.received)
      .classed('mcast-waiting', (r) => !r.g.total_senders)
      .attr('aria-pressed', (r) => r.g.addr === selected)
      .attr('aria-label', (r) => `Group ${r.g.addr}: ${r.g.total_senders} senders, ` +
                                 `${r.g.total_members} subscribers`);
    row.select('.mcast-hit').attr('x', x.group - 4).attr('y', (r) => r.y - 20)
      .attr('width', width - x.group + 4).attr('height', (r) => r.h + 30);

    row.each(function (r) {
      const g = d3.select(this);
      const mid = r.y + r.h / 2;
      const members = r.g.total_members;
      const problems = memberProblems(r.g);

      join(g, 'path', 'mcast-in', r.streams, (s) => s.key)
        .classed('mcast-in-unwanted', (s) => s.unwanted)
        .attr('d', (s) => ribbon(x.sender + NODE, s.from, x.group, s.y, s.h));
      join(g, 'path', 'mcast-out', r.received ? [r] : [])
        .attr('d', ribbon(x.group + NODE, r.y, x.subscriber, r.y, r.received));
      join(g, 'line', 'mcast-wait', members && !r.received ? [r] : [])
        .attr('x1', x.group + NODE).attr('x2', x.subscriber).attr('y1', mid).attr('y2', mid);
      join(g, 'rect', 'mcast-bar', members ? [x.group, x.subscriber] : [x.group])
        .attr('x', (at) => at).attr('y', r.y).attr('width', NODE)
        .attr('height', (at) => at === x.subscriber && r.received || r.h);

      const label = join(g, 'text', 'mcast-label', [r]).attr('x', x.group).attr('y', r.y - 6);
      join(label, 'tspan', 'mcast-addr', [r.g.addr]).call(write);
      join(label, 'tspan', 'mcast-rate', [formatBitrate(r.g.bps)]).attr('dx', 8).call(write);
      join(g, 'text', 'mcast-hosts', members ? [formatHosts(r.g.members, members)] : [])
        .attr('x', x.subscriber + NODE + 10).attr('y', mid + 4).call(write);
      join(g, 'text', 'mcast-member-problems', problems ? [problems] : []).classed('mcast-problem', true)
        .attr('x', x.subscriber + NODE + 10).attr('y', mid + 19).call(write);
      join(g, 'text', 'mcast-missing-end', [
        ...(r.streams.length ? [] : [NO_SENDER]), ...(members ? [] : [formatNoMembers(r.g)]),
      ], (t) => t === NO_SENDER).classed('mcast-problem', true).attr('y', mid + 4)
        .attr('x', (t) => t === NO_SENDER ? x.group - 10 : x.group + NODE + 10)
        .attr('text-anchor', (t) => t === NO_SENDER ? 'end' : 'start').call(write);
    });

    const node = join(svg, 'g', 'mcast-sender', senders, (s) => s.key)
      .classed('mcast-faded', (s) => isFaded(s.groups));
    node.each(function (s) {
      const g = d3.select(this);
      const y = s.y + s.h / 2 + 4;
      const rate = formatBitrate(s.bps);
      join(g, 'rect', 'mcast-sender-bar', [s])
        .attr('x', x.sender).attr('y', s.y).attr('width', NODE).attr('height', s.h);
      join(g, 'text', 'mcast-rate', [rate])
        .attr('x', x.sender - 10).attr('y', y).attr('text-anchor', 'end').call(write);
      join(g, 'text', 'mcast-addr', [s.label])
        .attr('x', x.sender - 10 - (rate ? 60 : 0)).attr('y', y)
        .attr('text-anchor', 'end').call(write);
    });
  };

  /* Where there is no room for a diagram: a line for each group */
  const drawList = (groups) => {
    groupButtons('#mcast-list', groups, 'mcast-item')
      .classed('mcast-selected', (g) => g.addr === selected)
      .each(function (g) {
        const button = d3.select(this);
        const senders = g.total_senders ? formatHosts(g.senders, g.total_senders) : NO_SENDER;
        const members = g.total_members ? formatHosts(g.members, g.total_members) : formatNoMembers(g);
        const problems = memberProblems(g);
        join(button, 'strong', 'mcast-addr', [g.addr]).call(write);
        join(button, 'span', 'mcast-rate', [formatBitrate(g.bps)]).call(write);
        join(button, 'span', 'mcast-ends', [senders + ' → ' + members + (problems ? ', ' + problems : '')])
          .classed('mcast-problem', hasProblem(g) || isOver(g)).call(write);
      });
  };

  /* Rows of text, of which the first is an address and no other row's. If there
   * are none, it says so. */
  const drawTable = (parent, name, headings, rows, total, none, isProblem = () => false) => {
    const table = join(parent, 'table', name, total ? [rows] : []);
    const addRow = (section, data, key) => join(section, 'tr', 'mcast-row', data, key);

    addRow(join(table, 'thead', 'mcast-part', [headings]), (h) => [h])
      .call((tr) => join(tr, 'th', 'mcast-cell', (h) => h).attr('scope', 'col').call(write));
    addRow(join(table, 'tbody', 'mcast-part', [rows]), (r) => r, (r) => r[0])
      .order().call((tr) => join(tr, 'td', 'mcast-cell', (r) => r)
        .classed('mcast-long', (t) => t.length > 30).call(write));
    addRow(join(table, 'tfoot', 'mcast-part', total > rows.length ? [rows] : []), [total - rows.length])
      .call((tr) => join(tr, 'td', 'mcast-cell', (n) => ['and ' + n + ' more'])
        .attr('colspan', headings.length).call(write));
    table.selectAll('tbody tr').each(function (row) {
      d3.select(this).selectAll('td').classed('mcast-problem', (t, column) => isProblem(row, column));
    });
    join(parent, 'p', name + '-none', total ? [] : [none]).classed('mcast-problem', true).call(write);
  };

  const drawDetails = (g) => {
    const senders = g.senders.map((s) => [s.addr, formatBitrate(s.bps), formatPacketRate(s.pps),
      s.idle_s > 1 ? formatTime(s.idle_s) + ' ago' : 'now', s.unwanted ? 'no' : 'yes']);

    const members = g.members.map((m) => [m.addr,
      /* Normal in IGMPv1 and v2: one host answers for all */
      formatTime(m.left_s) + (m.overdue ? ', ' + OVERDUE
        : m.presumed ? ', others answered for it' : ''),
      'v' + m.version, formatSources(m),
      shown.groups.filter((other) => other !== g && other.members.some((o) => o.addr === m.addr))
        .map((other) => other.addr).join(', ')]);
    /* Of big networks, not all subscribers are in the message */
    const isPartial = shown.total_groups > shown.groups.length ||
      shown.groups.some((other) => other.total_members > other.members.length);

    const details = d3.select('#mcast-details');
    details.select('strong').datum(g.addr).call(write);
    details.select('span').datum([COMMON_GROUPS[g.addr], formatBitrate(g.bps), formatPacketRate(g.pps)]
      .filter(Boolean).join(', ')).call(write);
    const tables = details.select('.mcast-tables');
    drawTable(tables, 'mcast-senders', ['Sender', 'Bitrate', 'Packets', 'Last packet', 'Wanted'],
              senders, g.total_senders, NO_SENDER);
    drawTable(tables, 'mcast-members', ['Subscriber', 'Expires in', 'IGMP', 'Wants',
              isPartial ? 'Also in (at least)' : 'Also in'], members, g.total_members, formatNoMembers(g),
              (row, column) => column === 1 && g.members.some((m) => m.overdue && m.addr === row[0]));
  };

  function render() {
    const p = shown;

    $('#mcast-off').toggle(!p.capturing);
    $('#mcast-on').toggle(p.capturing);
    if (!p.capturing) {
      return;
    }

    const common = p.groups.filter((g) => COMMON_GROUPS[g.addr]);
    const others = p.groups.filter((g) => !COMMON_GROUPS[g.addr]);
    const drawn = choose(others, showAll ? Infinity : MAX_GROUPS, selected);
    const hidden = others.length - drawn.length;
    const missing = p.total_groups - p.groups.length;
    const width = Math.floor($('#mcast-on').width());
    const hasRoom = width >= 700;
    const detailed = p.groups.find((g) => g.addr === selected);

    if (!detailed) {
      selected = null; /* it's gone */
    }
    $('#mcast-querier').text(formatQueriers(p.queriers));
    join(d3.select('#mcast-querier-problems'), 'p', 'mcast-querier-problem', formatQuerierProblems(p))
      .classed('mcast-problem mb-1', true).call(write);
    $('#mcast-none').toggle(p.groups.length === 0);
    $('#mcast-incomplete').toggle(p.incomplete);

    $('#mcast-diagram').toggle(hasRoom && drawn.length > 0);
    $('#mcast-list').toggle(!hasRoom);
    if (hasRoom) {
      drawDiagram(drawn, width);
    } else {
      drawList(drawn);
    }
    $('#mcast-missing').toggle(missing > 0)
      .text('Too many groups to show: ' + missing + ' are left out.');
    $('#mcast-more').toggle(others.length > MAX_GROUPS).text(showAll ? 'Show fewer groups'
      : 'and ' + hidden + (hidden === 1 ? ' more group' : ' more groups'));

    $('#mcast-common').toggle(common.length > 0);
    groupButtons('#mcast-common-groups', common, 'btn btn-link btn-sm mcast-common-group')
      .text((g) => COMMON_GROUPS[g.addr]);

    $('#mcast-details').toggle(!!detailed);
    if (detailed) {
      drawDetails(detailed);
    }
  }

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
    $('#mcast-more').on('click', () => {
      showAll = !showAll;
      render();
    });
  });
})(JT);
/* End of jittertrap-mcast.js */
