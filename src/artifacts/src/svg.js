import * as echarts from "echarts";
import { buildModel } from "./model.js";
export function renderSvg(block, evidence) {
  const { option } = buildModel(block, evidence);
  option.tooltip = { ...option.tooltip, show: false };
  const chart = echarts.init(null, null, {
    renderer: "svg",
    ssr: true,
    width: 960,
    height: 520,
  });
  try {
    chart.setOption(option);
    return chart.renderToSVGString();
  } finally {
    chart.dispose();
  }
}
