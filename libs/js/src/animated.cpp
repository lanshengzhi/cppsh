#include "runtime_impl.hpp"

namespace cppsh {

// ---- Native Animated API ----
JSValue JsRuntime::Impl::js_anim_value_set(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValue* data) {
  auto* self = from_ctx(ctx);
  uint32_t aid = 0;
  JS_ToUint32(ctx, &aid, data[0]);
  double v = 0.0;
  if (argc > 0) JS_ToFloat64(ctx, &v, argv[0]);
  self->ops.push_back(OpAnimation{AnimOpSetValue{aid, v}});
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_anim_value_stop(JSContext* ctx, JSValueConst, int, JSValueConst*, int, JSValue* data) {
  auto* self = from_ctx(ctx);
  uint32_t aid = 0;
  JS_ToUint32(ctx, &aid, data[0]);
  self->ops.push_back(OpAnimation{AnimOpStop{aid}});
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_anim_value_interpolate(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValue* data) {
  if (argc < 2 || !JS_IsArray(argv[0]) || !JS_IsArray(argv[1])) {
    return JS_ThrowTypeError(ctx, "interpolate expects ([inMin, inMax], [outMin, outMax])");
  }
  uint32_t aid = 0;
  JS_ToUint32(ctx, &aid, data[0]);

  double in_min = 0, in_max = 1, out_min = 0, out_max = 1;
  JSValue a0 = JS_GetPropertyUint32(ctx, argv[0], 0);
  JSValue a1 = JS_GetPropertyUint32(ctx, argv[0], 1);
  JSValue b0 = JS_GetPropertyUint32(ctx, argv[1], 0);
  JSValue b1 = JS_GetPropertyUint32(ctx, argv[1], 1);
  JS_ToFloat64(ctx, &in_min, a0);
  JS_ToFloat64(ctx, &in_max, a1);
  JS_ToFloat64(ctx, &out_min, b0);
  JS_ToFloat64(ctx, &out_max, b1);
  JS_FreeValue(ctx, a0);
  JS_FreeValue(ctx, a1);
  JS_FreeValue(ctx, b0);
  JS_FreeValue(ctx, b1);

  bool clamp = true;
  if (argc >= 3 && JS_IsObject(argv[2]) && !JS_IsNull(argv[2])) {
    JSValue cv = JS_GetPropertyStr(ctx, argv[2], "clamp");
    if (!JS_IsUndefined(cv)) clamp = JS_ToBool(ctx, cv) > 0;
    JS_FreeValue(ctx, cv);
  }

  JSValue desc = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(ctx, desc, "__cppsh_anim_id", JS_NewUint32(ctx, aid), JS_PROP_C_W_E);
  JSValue rng = JS_NewArray(ctx);
  JS_SetPropertyUint32(ctx, rng, 0, JS_NewFloat64(ctx, in_min));
  JS_SetPropertyUint32(ctx, rng, 1, JS_NewFloat64(ctx, in_max));
  JS_SetPropertyUint32(ctx, rng, 2, JS_NewFloat64(ctx, out_min));
  JS_SetPropertyUint32(ctx, rng, 3, JS_NewFloat64(ctx, out_max));
  JS_SetPropertyUint32(ctx, rng, 4, JS_NewBool(ctx, clamp ? 1 : 0));
  JS_DefinePropertyValueStr(ctx, desc, "__cppsh_anim_range", rng, JS_PROP_C_W_E);
  return desc;
}

JSValue JsRuntime::Impl::js_animated_value(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  double initial = 0.0;
  if (argc > 0 && JS_IsNumber(argv[0])) {
    JS_ToFloat64(ctx, &initial, argv[0]);
  }
  AnimId aid = self->next_anim_id++;
  self->ops.push_back(OpAnimation{AnimOpCreate{aid, initial}});
  self->graph.on_cleanup([self, aid]() { self->ops.push_back(OpAnimation{AnimOpDestroy{aid}}); });

  JSValue obj = JS_NewObject(ctx);
  JSValue id_val = JS_NewUint32(ctx, aid);
  JS_DefinePropertyValueStr(ctx, obj, "__cppsh_anim_id", JS_DupValue(ctx, id_val), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, obj, "set", JS_NewCFunctionData(ctx, &Impl::js_anim_value_set, 1, 0, 1, &id_val), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, obj, "stop", JS_NewCFunctionData(ctx, &Impl::js_anim_value_stop, 0, 0, 1, &id_val), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      obj,
      "interpolate",
      JS_NewCFunctionData(ctx, &Impl::js_anim_value_interpolate, 3, 0, 1, &id_val),
      JS_PROP_C_W_E);
  JS_FreeValue(ctx, id_val);
  return obj;
}

JSValue JsRuntime::Impl::js_animated_timing(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 2 || !JS_IsObject(argv[0]) || !JS_IsObject(argv[1])) {
    return JS_ThrowTypeError(ctx, "Animated.timing expects (animValue, config)");
  }
  JSValue id_v = JS_GetProperty(ctx, argv[0], self->atoms.anim_id);
  uint32_t aid = 0;
  if (!JS_IsNumber(id_v) || JS_ToUint32(ctx, &aid, id_v) != 0) {
    JS_FreeValue(ctx, id_v);
    return JS_ThrowTypeError(ctx, "invalid Animated.value");
  }
  JS_FreeValue(ctx, id_v);

  AnimOpStartTiming op;
  op.id = aid;
  JSValue tv = JS_GetPropertyStr(ctx, argv[1], "toValue");
  if (JS_IsNumber(tv)) JS_ToFloat64(ctx, &op.to_value, tv);
  JS_FreeValue(ctx, tv);

  JSValue dv = JS_GetPropertyStr(ctx, argv[1], "duration");
  if (JS_IsNumber(dv)) JS_ToFloat64(ctx, &op.duration_ms, dv);
  JS_FreeValue(ctx, dv);

  JSValue ev = JS_GetPropertyStr(ctx, argv[1], "easing");
  if (JS_IsString(ev)) {
    std::string e = js_to_std_string(ctx, ev);
    if (e == "linear") op.easing = EasingKind::Linear;
    else if (e == "ease-in") op.easing = EasingKind::EaseIn;
    else if (e == "ease-out") op.easing = EasingKind::EaseOut;
    else op.easing = EasingKind::EaseInOut;
  }
  JS_FreeValue(ctx, ev);

  self->ops.push_back(OpAnimation{op});
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_animated_spring(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 2 || !JS_IsObject(argv[0]) || !JS_IsObject(argv[1])) {
    return JS_ThrowTypeError(ctx, "Animated.spring expects (animValue, config)");
  }
  JSValue id_v = JS_GetProperty(ctx, argv[0], self->atoms.anim_id);
  uint32_t aid = 0;
  if (!JS_IsNumber(id_v) || JS_ToUint32(ctx, &aid, id_v) != 0) {
    JS_FreeValue(ctx, id_v);
    return JS_ThrowTypeError(ctx, "invalid Animated.value");
  }
  JS_FreeValue(ctx, id_v);

  AnimOpStartSpring op;
  op.id = aid;
  JSValue tv = JS_GetPropertyStr(ctx, argv[1], "toValue");
  if (JS_IsNumber(tv)) JS_ToFloat64(ctx, &op.to_value, tv);
  JS_FreeValue(ctx, tv);

  JSValue sv = JS_GetPropertyStr(ctx, argv[1], "stiffness");
  if (JS_IsNumber(sv)) JS_ToFloat64(ctx, &op.stiffness, sv);
  JS_FreeValue(ctx, sv);

  JSValue dv = JS_GetPropertyStr(ctx, argv[1], "damping");
  if (JS_IsNumber(dv)) JS_ToFloat64(ctx, &op.damping, dv);
  JS_FreeValue(ctx, dv);

  JSValue mv = JS_GetPropertyStr(ctx, argv[1], "mass");
  if (JS_IsNumber(mv)) JS_ToFloat64(ctx, &op.mass, mv);
  JS_FreeValue(ctx, mv);

  self->ops.push_back(OpAnimation{op});
  return JS_UNDEFINED;
}

}  // namespace cppsh
