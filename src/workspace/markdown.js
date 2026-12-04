import MarkdownIt from "markdown-it";
const parser = new MarkdownIt({ html: false, linkify: false, breaks: true });
parser.validateLink = (value) =>
  /^(https?:\/\/|mailto:|evidence:[a-zA-Z0-9_-]+$)/.test(value);
parser.renderer.rules.image = (tokens, index) =>
  parser.utils.escapeHtml(tokens[index].content);
parser.renderer.rules.link_open = (tokens, index, options, env, self) => {
  if (!tokens[index].attrGet("href").startsWith("evidence:")) {
    tokens[index].attrSet("target", "_blank");
    tokens[index].attrSet("rel", "noopener noreferrer");
  }
  return self.renderToken(tokens, index, options);
};
export const markdown = (text) => parser.render(text);
