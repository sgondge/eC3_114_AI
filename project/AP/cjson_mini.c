/* Compact cJSON subset for eCook3 AP: parse, object lookup, type checks, delete.
 * Command JSON is a small object (optional nested "data"). Full cJSON is ~2.1 KB. */
#include "cJSON.h"
#include <stdlib.h>
#include <string.h>

#define MINI_JSON_NEST 8

static const char *skip_ws(const char *p) {
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
		p++;
	}
	return p;
}

static cJSON *new_item(int type) {
	cJSON *n = (cJSON *)malloc(sizeof(cJSON));
	if (n == NULL) {
		return NULL;
	}
	memset(n, 0, sizeof(cJSON));
	n->type = type;
	return n;
}

void cJSON_Delete(cJSON *item) {
	while (item != NULL) {
		cJSON *next = item->next;
		if (item->child != NULL) {
			cJSON_Delete(item->child);
		}
		free(item->valuestring);
		free(item->string);
		free(item);
		item = next;
	}
}

static char *parse_string_raw(const char **pp) {
	const char *p = *pp;
	char *out;
	char *w;
	size_t cap;
	if (*p != '"') {
		return NULL;
	}
	p++;
	cap = strlen(p) + 1U;
	out = (char *)malloc(cap);
	if (out == NULL) {
		return NULL;
	}
	w = out;
	while (*p && *p != '"') {
		char c = *p++;
		if (c == '\\') {
			char e = *p++;
			if (e == '"' || e == '\\' || e == '/') {
				c = e;
			} else if (e == 'b') {
				c = '\b';
			} else if (e == 'f') {
				c = '\f';
			} else if (e == 'n') {
				c = '\n';
			} else if (e == 'r') {
				c = '\r';
			} else if (e == 't') {
				c = '\t';
			} else if (e == 'u') {
				unsigned v = 0;
				int i;
				for (i = 0; i < 4; i++) {
					char h = *p++;
					v <<= 4;
					if (h >= '0' && h <= '9') {
						v |= (unsigned)(h - '0');
					} else if (h >= 'a' && h <= 'f') {
						v |= (unsigned)(h - 'a' + 10);
					} else if (h >= 'A' && h <= 'F') {
						v |= (unsigned)(h - 'A' + 10);
					} else {
						free(out);
						return NULL;
					}
				}
				c = (v < 128U) ? (char)v : '?';
			} else {
				free(out);
				return NULL;
			}
		}
		*w++ = c;
	}
	if (*p != '"') {
		free(out);
		return NULL;
	}
	*w = '\0';
	*pp = p + 1;
	return out;
}

static cJSON *parse_value(const char **pp, int depth);

static cJSON *parse_object_or_array(const char **pp, int depth, int is_obj) {
	cJSON *node = new_item(is_obj ? cJSON_Object : cJSON_Array);
	cJSON *tail = NULL;
	const char *p;
	char end = is_obj ? '}' : ']';
	if (node == NULL) {
		return NULL;
	}
	p = skip_ws(*pp + 1);
	if (*p == end) {
		*pp = p + 1;
		return node;
	}
	for (;;) {
		cJSON *child;
		char *key = NULL;
		if (is_obj) {
			key = parse_string_raw(&p);
			if (key == NULL) {
				cJSON_Delete(node);
				return NULL;
			}
			p = skip_ws(p);
			if (*p != ':') {
				free(key);
				cJSON_Delete(node);
				return NULL;
			}
			p = skip_ws(p + 1);
		}
		child = parse_value(&p, depth + 1);
		if (child == NULL) {
			free(key);
			cJSON_Delete(node);
			return NULL;
		}
		child->string = key;
		if (tail == NULL) {
			node->child = child;
		} else {
			tail->next = child;
			child->prev = tail;
		}
		tail = child;
		p = skip_ws(p);
		if (*p == end) {
			*pp = p + 1;
			return node;
		}
		if (*p != ',') {
			cJSON_Delete(node);
			return NULL;
		}
		p = skip_ws(p + 1);
	}
}

static cJSON *parse_value(const char **pp, int depth) {
	const char *p = skip_ws(*pp);
	cJSON *n;
	if (depth > MINI_JSON_NEST) {
		return NULL;
	}
	if (*p == '{') {
		n = parse_object_or_array(&p, depth, 1);
		*pp = p;
		return n;
	}
	if (*p == '[') {
		n = parse_object_or_array(&p, depth, 0);
		*pp = p;
		return n;
	}
	if (*p == '"') {
		n = new_item(cJSON_String);
		if (n == NULL) {
			return NULL;
		}
		n->valuestring = parse_string_raw(&p);
		if (n->valuestring == NULL) {
			cJSON_Delete(n);
			return NULL;
		}
		*pp = p;
		return n;
	}
	if (*p == '-' || (*p >= '0' && *p <= '9')) {
		char *end = NULL;
		n = new_item(cJSON_Number);
		if (n == NULL) {
			return NULL;
		}
		n->valuedouble = strtod(p, &end);
		if (end == p) {
			cJSON_Delete(n);
			return NULL;
		}
		n->valueint = (int)n->valuedouble;
		*pp = end;
		return n;
	}
	if (strncmp(p, "true", 4) == 0) {
		*pp = p + 4;
		return new_item(cJSON_True);
	}
	if (strncmp(p, "false", 5) == 0) {
		*pp = p + 5;
		return new_item(cJSON_False);
	}
	if (strncmp(p, "null", 4) == 0) {
		*pp = p + 4;
		return new_item(cJSON_NULL);
	}
	return NULL;
}

cJSON *cJSON_Parse(const char *value) {
	const char *p;
	cJSON *n;
	if (value == NULL) {
		return NULL;
	}
	p = value;
	n = parse_value(&p, 0);
	return n;
}

cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON *object, const char *string) {
	cJSON *c;
	if (object == NULL || string == NULL) {
		return NULL;
	}
	for (c = object->child; c != NULL; c = c->next) {
		if (c->string != NULL && strcmp(c->string, string) == 0) {
			return c;
		}
	}
	return NULL;
}

cJSON_bool cJSON_IsString(const cJSON *item) {
	return (item != NULL && (item->type & 0xFF) == cJSON_String) ? 1 : 0;
}

cJSON_bool cJSON_IsNumber(const cJSON *item) {
	return (item != NULL && (item->type & 0xFF) == cJSON_Number) ? 1 : 0;
}

cJSON_bool cJSON_IsBool(const cJSON *item) {
	return (item != NULL && ((item->type & (cJSON_True | cJSON_False)) != 0)) ? 1 : 0;
}

cJSON_bool cJSON_IsTrue(const cJSON *item) {
	return (item != NULL && (item->type & 0xFF) == cJSON_True) ? 1 : 0;
}
