import assert from "node:assert/strict";

export async function selectAppsModel(page, selected) {
  await page.getByRole("button", { name: "Models", exact: true }).click();
  await page
    .getByPlaceholder("Search models", { exact: true })
    .fill(selected.model_label);
  await page
    .getByRole("option")
    .filter({
      has: page.getByText(selected.model_label, { exact: true }),
    })
    .first()
    .click();
  await page.keyboard.press("Escape");
  await page.getByText(selected.model_label, { exact: true }).waitFor();
}

export function assertModelRequest(body, selected) {
  assert.equal(
    body.model.id,
    selected.model_id,
    "Apps requested a different model",
  );
  assert.equal(
    body.model.provider,
    selected.provider,
    "Apps requested a different provider",
  );
  const identity = { model_id: body.model.id, provider: body.model.provider };
  if (selected.custom_provider_name) {
    assert.equal(body.model.customProviderName, selected.custom_provider_name);
    const provider = body.customProviders.find(
      (item) => item.name === selected.custom_provider_name,
    );
    assert(provider, "Apps custom provider configuration missing");
    assert.equal(
      provider.baseUrl,
      selected.base_url,
      "Apps requested a different base URL",
    );
    assert.equal(provider.protocol, "openai-compatible");
    assert.equal(provider.useChatCompletions, false);
    identity.base_url = provider.baseUrl;
    identity.custom_provider_name = provider.name;
  }
  return identity;
}
