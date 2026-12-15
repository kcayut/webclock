"""Join a server-managed group with its six-character invitation."""
import re

from aiohttp import DummyCookieJar
import voluptuous as vol

from homeassistant.config_entries import ConfigFlow, OptionsFlow
from homeassistant.core import callback
from homeassistant.helpers.aiohttp_client import async_create_clientsession
from homeassistant.helpers.selector import TextSelector, TextSelectorConfig, TextSelectorType

from .api import ApiError, WebClockClient, normalize_url
from .const import (CONF_CLEAR_WRITE_TOKEN, CONF_CODE, CONF_DEVICE_EVENTS, CONF_EMIT, CONF_LEAD, CONF_TOKEN,
                    CONF_URL, CONF_WRITE_TOKEN, DOMAIN)


class WebClockConfigFlow(ConfigFlow, domain=DOMAIN):
    VERSION = 1
    _client = None

    async def async_step_user(self, user_input=None):
        return await self._join_form("user", user_input)

    async def async_step_reauth(self, entry_data):
        return await self.async_step_reauth_confirm()

    async def async_step_reauth_confirm(self, user_input=None):
        return await self._join_form("reauth_confirm", user_input)

    async def async_step_reconfigure(self, user_input=None):
        return await self._join_form("reconfigure", user_input)

    async def _join_form(self, step, user_input):
        errors = {}
        entry = self._get_reauth_entry() if step == "reauth_confirm" else None
        if step == "reconfigure":
            entry = self._get_reconfigure_entry()
        if user_input:
            try:
                url = normalize_url(entry.data[CONF_URL] if step == "reauth_confirm" else user_input[CONF_URL])
                code = user_input[CONF_CODE].strip().upper()
                if not re.fullmatch(r"[A-Z0-9]{6}", code):
                    raise ValueError("invalid_code")
                if self._client is None or self._client.url != url:
                    session = async_create_clientsession(self.hass, cookie_jar=DummyCookieJar())
                    self._client = WebClockClient(session, url)
                identity = await self._client.join(code)
            except ValueError as error:
                errors["base"] = "invalid_code" if str(error) == "invalid_code" else "invalid_url"
            except ApiError as error:
                errors["base"] = error.code if error.code in {
                    "invalid_invitation", "rate_limited", "https_required", "join_attempt_conflict"
                } else "cannot_connect"
            else:
                data = {CONF_URL: url, CONF_TOKEN: self._client.token, "device_id": identity["device_id"]}
                unique_id = url + "|" + identity["device_id"]
                if step == "reconfigure":
                    # Pair with a fresh credential; never send either old credential to the new address.
                    session = async_create_clientsession(self.hass, cookie_jar=DummyCookieJar())
                    old_client = WebClockClient(session, entry.data[CONF_URL], entry.data[CONF_TOKEN])
                    reason = "reconfigure_successful"
                    try:
                        await old_client.request("token/leave", {})
                    except ApiError:
                        reason = "reconfigure_successful_cleanup_required"
                    options = dict(entry.options)
                    options.pop(CONF_WRITE_TOKEN, None)
                    options.pop(CONF_DEVICE_EVENTS, None)
                    return self.async_update_reload_and_abort(
                        entry, data=data, unique_id=unique_id, options=options, reason=reason)
                if entry:
                    return self.async_update_reload_and_abort(entry, data=data, unique_id=unique_id)
                await self.async_set_unique_id(unique_id)
                self._abort_if_unique_id_configured()
                return self.async_create_entry(title="WebClock", data=data)
        fields = {}
        if step != "reauth_confirm":
            fields[vol.Required(CONF_URL)] = TextSelector(TextSelectorConfig(type=TextSelectorType.URL))
        fields[vol.Required(CONF_CODE)] = TextSelector(TextSelectorConfig(type=TextSelectorType.PASSWORD))
        suggested = user_input or ({CONF_URL: entry.data[CONF_URL]} if step == "reconfigure" else {})
        schema = self.add_suggested_values_to_schema(vol.Schema(fields), suggested)
        return self.async_show_form(step_id=step, data_schema=schema, errors=errors)

    @staticmethod
    @callback
    def async_get_options_flow(config_entry):
        return WebClockOptionsFlow()


class WebClockOptionsFlow(OptionsFlow):
    async def async_step_init(self, user_input=None):
        errors = {}
        if user_input is not None:
            token = user_input.get(CONF_WRITE_TOKEN, "").strip()
            lead = user_input.get(CONF_LEAD, 0)
            if type(lead) is not int or not 0 <= lead <= 60:
                errors["base"] = "invalid_lead"
            elif token and not re.fullmatch(r"[\x21-\x7e]{1,512}", token):
                errors["base"] = "invalid_write_token"
            else:
                options = dict(self.config_entry.options)
                options[CONF_EMIT] = user_input.get(CONF_EMIT, False)
                if lead:
                    options[CONF_LEAD] = lead
                else:
                    options.pop(CONF_LEAD, None)
                if user_input.get(CONF_CLEAR_WRITE_TOKEN):
                    options.pop(CONF_WRITE_TOKEN, None)
                elif token:
                    options[CONF_WRITE_TOKEN] = token
                if user_input.get(CONF_DEVICE_EVENTS) and not user_input.get(CONF_CLEAR_WRITE_TOKEN):
                    if options.get(CONF_WRITE_TOKEN):
                        options[CONF_DEVICE_EVENTS] = True
                    else:
                        errors["base"] = "missing_event_token"
                else:
                    options.pop(CONF_DEVICE_EVENTS, None)
                if not errors:
                    return self.async_create_entry(data=options)
        return self.async_show_form(step_id="init", errors=errors, data_schema=vol.Schema({
            vol.Optional(CONF_EMIT, default=self.config_entry.options.get(CONF_EMIT, False)): bool,
            vol.Optional(CONF_LEAD, default=self.config_entry.options.get(CONF_LEAD, 0)):
                vol.All(vol.Coerce(int), vol.Range(min=0, max=60)),
            vol.Optional(CONF_DEVICE_EVENTS, default=self.config_entry.options.get(CONF_DEVICE_EVENTS, False)): bool,
            vol.Optional(CONF_WRITE_TOKEN): TextSelector(TextSelectorConfig(type=TextSelectorType.PASSWORD)),
            vol.Optional(CONF_CLEAR_WRITE_TOKEN, default=False): bool,
        }))
