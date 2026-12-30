export const panelAspect = 512 / 320;

const fitPanelToViewport = (maxWidth, maxHeight) => Math.max(1, Math.min(maxWidth, maxHeight * panelAspect));

export const panelFitBounds = (innerWidth, innerHeight, padding, gap, fixedRects) => {
  let left = padding;
  let right = innerWidth - padding;
  for (const rect of fixedRects) {
    if (rect.width <= 0 || rect.height <= 0) continue;
    if (rect.x <= padding + 1) left = Math.max(left, rect.x + rect.width + gap);
    else if (rect.x + rect.width >= innerWidth - padding - 1) right = Math.min(right, rect.x - gap);
  }
  const maxHeight = Math.max(1, innerHeight - padding * 2);
  const width = fitPanelToViewport(Math.max(1, right - left), maxHeight);
  return { left, right, width };
};

export const anchoredResizeX = (bounds, anchorRight, width) =>
  Math.max(bounds.left, Math.min(anchorRight, bounds.right) - width);

export const fitPanelWidth = (width, { minWidth, maxWidth }) => {
  const lower = Math.min(minWidth, maxWidth);
  return Math.max(lower, Math.min(width, maxWidth));
};

export const resizePanelWidth = (start, dx, dy, limits) => {
  const scaleX = 1 + dx / start.width;
  const scaleY = 1 + dy / start.height;
  const scale = Math.abs(scaleX - 1) >= Math.abs(scaleY - 1) ? scaleX : scaleY;
  return fitPanelWidth(start.width * scale, limits);
};
