// Appearance only: preserve saved data, axis mappings, zoom and selections.
export function chartAppearance(option, dark) {
  const text = dark ? "#e6edf3" : "#1f2328";
  const border = dark ? "#30363d" : "#d0d7de";
  const background = dark ? "#161b22" : "#ffffff";
  const appearance = {
    textStyle: { color: text },
    title: { textStyle: { color: text } },
    legend: { textStyle: { color: text } },
    tooltip: {
      backgroundColor: background,
      borderColor: border,
      textStyle: { color: text },
    },
    series: option.series.map(() => ({
      label: { color: text },
      emphasis: { label: { color: text } },
    })),
  };
  for (const axis of ["xAxis", "yAxis"])
    if (option[axis])
      appearance[axis] = {
        axisLabel: { color: text },
        nameTextStyle: { color: text },
        axisLine: { lineStyle: { color: border } },
        splitLine: { lineStyle: { color: border } },
      };
  if (option.visualMap) appearance.visualMap = { textStyle: { color: text } };
  if (option.dataZoom)
    appearance.dataZoom = option.dataZoom.map(() => ({
      textStyle: { color: text },
      borderColor: border,
      backgroundColor: background,
    }));
  return appearance;
}
