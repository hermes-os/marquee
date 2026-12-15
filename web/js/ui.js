// DOM helpers. Text always goes in as text nodes and attributes through
// setAttribute with fixed names, never through innerHTML, so a title named
// `<img onerror=...>` renders as those characters and runs nothing.

const SVG_NS = 'http://www.w3.org/2000/svg';

export function h(tag, props = {}, ...children) {
  const element = document.createElement(tag);
  for (const [key, value] of Object.entries(props || {})) {
    if (value === undefined || value === null || value === false) continue;
    if (key === 'class') element.className = value;
    else if (key === 'text') element.textContent = String(value);
    else if (key === 'on') {
      for (const [event, handler] of Object.entries(value)) element.addEventListener(event, handler);
    } else if (key === 'dataset') {
      for (const [name, data] of Object.entries(value)) element.dataset[name] = String(data);
    } else if (key === 'style') {
      for (const [name, data] of Object.entries(value)) element.style.setProperty(name, String(data));
    } else if (key in element && typeof value !== 'string') {
      element[key] = value;
    } else {
      element.setAttribute(key, value === true ? '' : String(value));
    }
  }
  append(element, children);
  return element;
}

export function append(parent, ...children) {
  for (const child of children.flat(Infinity)) {
    if (child === undefined || child === null || child === false) continue;
    parent.append(child instanceof Node ? child : document.createTextNode(String(child)));
  }
  return parent;
}

export function clear(element) {
  while (element.firstChild) element.firstChild.remove();
  return element;
}

// Marquee's own 24-unit glyphs: plain strokes on a 24 x 24 grid (solid where
// `solid` is set) with an optional short label, so no icon font or remote
// asset is needed offline.
const ICONS = {
  home: { d: 'M3.5 11.5 12 4l8.5 7.5M6 10v10h4.5v-6h3v6H18V10' },
  film: { d: 'M4 4h16v16H4zM8 4v16M16 4v16M4 9h4M4 15h4M16 9h4M16 15h4' },
  tv: { d: 'M3 5.5h18v12H3zM8.5 21h7M12 17.5V21' },
  search: { d: 'M16 10.5a5.5 5.5 0 1 1-11 0 5.5 5.5 0 0 1 11 0zM14.5 14.5 20 20' },
  cloud: { d: 'M7 18.5h10.5a4 4 0 0 0 .3-8A6 6 0 0 0 6.3 9.8 4.4 4.4 0 0 0 7 18.5z' },
  gear: { d: 'M12 6.5a5.5 5.5 0 1 1 0 11 5.5 5.5 0 0 1 0-11zM12 10a2 2 0 1 1 0 4 2 2 0 0 1 0-4zM12 2.5v4M12 17.5v4M2.5 12h4M17.5 12h4M5.3 5.3l2.8 2.8M15.9 15.9l2.8 2.8M5.3 18.7l2.8-2.8M15.9 8.1l2.8-2.8' },
  play: { d: 'M7 4.5v15L19.5 12z', solid: true },
  pause: { d: 'M6 5h4v14H6zM14 5h4v14h-4z', solid: true },
  back: { d: 'M19.5 12h-15M11 5.5 4.5 12l6.5 6.5' },
  close: { d: 'M6 6l12 12M18 6 6 18' },
  replay10: { d: 'M4.5 13a7.5 7.5 0 1 0 2.2-5.3M4.5 4v4.5H9', label: '10' },
  forward30: { d: 'M19.5 13a7.5 7.5 0 1 1-2.2-5.3M19.5 4v4.5H15', label: '30' },
  restart: { d: 'M4.5 13a7.5 7.5 0 1 0 2.2-5.3M4.5 4v4.5H9' },
  cc: { d: 'M3 5.5h18v13H3z', label: 'CC' },
  next: { d: 'M6 6v12l8.5-6zM18 6v12' },
  fullscreen: { d: 'M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5' },
  shuffle: { d: 'M3.5 7H7l10 10h3.5M3.5 17H7l3-3M14 10l3-3h3.5M18.5 5l2 2-2 2M18.5 15l2 2-2 2' },
  check: { d: 'M5 12.5l4.5 4.5L19 7' },
  add: { d: 'M12 5v14M5 12h14' },
  person: { d: 'M16 8a4 4 0 1 1-8 0 4 4 0 0 1 8 0zM4.5 20.5a7.5 7.5 0 0 1 15 0' },
};

export function icon(name, label = '') {
  const glyph = ICONS[name] || ICONS.play;
  const svg = document.createElementNS(SVG_NS, 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('class', 'icon');
  svg.setAttribute('aria-hidden', label ? 'false' : 'true');
  if (label) svg.setAttribute('aria-label', label);
  const path = document.createElementNS(SVG_NS, 'path');
  path.setAttribute('d', glyph.d);
  if (glyph.solid) {
    path.setAttribute('fill', 'currentColor');
  } else {
    path.setAttribute('fill', 'none');
    path.setAttribute('stroke', 'currentColor');
    path.setAttribute('stroke-width', '2');
    path.setAttribute('stroke-linecap', 'round');
    path.setAttribute('stroke-linejoin', 'round');
  }
  svg.append(path);
  if (glyph.label) {
    const text = document.createElementNS(SVG_NS, 'text');
    text.setAttribute('x', '12');
    text.setAttribute('y', name === 'cc' ? '15' : '16.2');
    text.setAttribute('text-anchor', 'middle');
    text.setAttribute('font-size', glyph.label.length > 1 && name !== 'cc' ? '7' : '7.5');
    text.setAttribute('font-weight', '700');
    text.setAttribute('fill', 'currentColor');
    text.append(document.createTextNode(glyph.label));
    svg.append(text);
  }
  return svg;
}

export function button(label, { iconName = '', onClick, className = 'btn', title = '' } = {}) {
  return h('button', { type: 'button', class: className, 'aria-label': title || label || undefined, on: onClick ? { click: onClick } : undefined },
    iconName ? icon(iconName) : null, label ? h('span', { text: label }) : null);
}

// Runs at most `limit` tasks at once, so a long poster grid does not open a
// hundred requests to a phone's server at the same moment.
export function limiter(limit) {
  let active = 0;
  const queue = [];
  const pump = () => {
    while (active < limit && queue.length > 0) {
      const { task, resolve, reject } = queue.shift();
      active += 1;
      Promise.resolve().then(task).then(resolve, reject).finally(() => {
        active -= 1;
        pump();
      });
    }
  };
  return (task) => new Promise((resolve, reject) => {
    queue.push({ task, resolve, reject });
    pump();
  });
}
