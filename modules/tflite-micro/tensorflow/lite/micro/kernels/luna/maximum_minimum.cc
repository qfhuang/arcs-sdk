/* Copyright 2026 The TensorFlow Authors. All Rights Reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
==============================================================================*/
#include "tensorflow/lite/micro/kernels/luna/maximum_minimum.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "tensorflow/lite/c/common.h"
#include "tensorflow/lite/micro/kernels/kernel_util.h"
#include "tensorflow/lite/micro/micro_context.h"
#include "tensorflow/lite/micro/micro_interpreter_graph.h"
#include "tensorflow/lite/micro/micro_log.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace tflite {
namespace luna {
namespace {

constexpr int kMinimumInputTensor1 = 0;
constexpr int kMinimumInputTensor2 = 1;
constexpr int kMinimumOutputTensor = 0;
constexpr int kMaxMinimumFusionRecords = 96;

struct MinimumKernelData {
  int input1_elements;
  int input2_elements;
  int output_elements;
  int source_tensor_index;
  int output_tensor_index;
  bool can_use_quantized;
  bool can_use_reference;
  bool can_use_fused;
};

struct MinimumFusionRecord {
  bool valid;
  bool produced;
  bool direct_output;
  const void* graph_id;
  int subgraph_index;
  int source_tensor_index;
  int output_tensor_index;
  int32_t activation_max;
};

int g_quantized_eval_count = 0;
int g_fallback_eval_count = 0;
int g_fused_eval_count = 0;
LunaKernelProfileStats g_quantized_profile;
LunaKernelProfileStats g_fallback_profile;
LunaKernelProfileStats g_fused_profile;
MinimumFusionRecord g_fusion_records[kMaxMinimumFusionRecords];

int ElementCount(const TfLiteIntArray* dims) {
  if (dims == nullptr) {
    return 0;
  }

  int count = 1;
  for (int i = 0; i < dims->size; ++i) {
    count *= dims->data[i];
  }
  return count;
}

bool SameQuantization(const TfLiteTensor* a, const TfLiteTensor* b) {
  constexpr float kTolerance = 1.0e-6f;
  return a != nullptr && b != nullptr &&
         std::fabs(a->params.scale - b->params.scale) <= kTolerance &&
         a->params.zero_point == b->params.zero_point;
}

bool SameShape(const TfLiteTensor* a, const TfLiteTensor* b) {
  return a != nullptr && b != nullptr && TfLiteIntArrayEqual(a->dims, b->dims);
}

bool GetCurrentGraph(TfLiteContext* context, MicroInterpreterGraph** graph,
                     int* subgraph_index) {
  MicroContext* micro_context = GetMicroContext(context);
  if (micro_context == nullptr) {
    return false;
  }

  auto* interpreter_graph =
      static_cast<MicroInterpreterGraph*>(&micro_context->graph());
  if (interpreter_graph == nullptr) {
    return false;
  }

  *graph = interpreter_graph;
  *subgraph_index = interpreter_graph->GetCurrentSubgraphIndex();
  return true;
}

bool OpConsumesTensor(const TfLiteNode& node, int tensor_index) {
  if (node.inputs == nullptr) {
    return false;
  }
  for (int i = 0; i < node.inputs->size; ++i) {
    if (node.inputs->data[i] == tensor_index) {
      return true;
    }
  }
  return false;
}

bool OpProducesTensor(const TfLiteNode& node, int tensor_index) {
  if (node.outputs == nullptr) {
    return false;
  }
  for (int i = 0; i < node.outputs->size; ++i) {
    if (node.outputs->data[i] == tensor_index) {
      return true;
    }
  }
  return false;
}

bool IsFusableProducer(const TFLMRegistration* registration) {
  return registration != nullptr &&
         (registration->builtin_code == BuiltinOperator_CONV_2D ||
          registration->builtin_code == BuiltinOperator_DEPTHWISE_CONV_2D);
}

bool TensorHasSingleFusableConsumer(TfLiteContext* context, int tensor_index) {
  MicroInterpreterGraph* graph = nullptr;
  int subgraph_index = 0;
  if (!GetCurrentGraph(context, &graph, &subgraph_index)) {
    return false;
  }

  const uint32_t operator_count = graph->NumOperators(subgraph_index);
  int consumer_count = 0;
  bool has_fusable_producer = false;
  for (uint32_t op_index = 0; op_index < operator_count; ++op_index) {
    const NodeAndRegistration* node_and_registration =
        graph->GetNodeAndRegistration(subgraph_index, op_index);
    if (node_and_registration == nullptr) {
      return false;
    }

    if (OpConsumesTensor(node_and_registration->node, tensor_index)) {
      ++consumer_count;
    }
    if (OpProducesTensor(node_and_registration->node, tensor_index) &&
        IsFusableProducer(node_and_registration->registration)) {
      has_fusable_producer = true;
    }
  }
  return has_fusable_producer && consumer_count == 1;
}

MinimumFusionRecord* FindFusionRecord(const void* graph_id, int subgraph_index,
                                      int source_tensor_index) {
  for (int i = 0; i < kMaxMinimumFusionRecords; ++i) {
    MinimumFusionRecord& record = g_fusion_records[i];
    if (record.valid && record.graph_id == graph_id &&
        record.subgraph_index == subgraph_index &&
        record.source_tensor_index == source_tensor_index) {
      return &record;
    }
  }
  return nullptr;
}

MinimumFusionRecord* AllocateFusionRecord() {
  for (int i = 0; i < kMaxMinimumFusionRecords; ++i) {
    if (!g_fusion_records[i].valid) {
      return &g_fusion_records[i];
    }
  }
  return nullptr;
}

bool RegisterFusionRecord(TfLiteContext* context, int source_tensor_index,
                          int output_tensor_index, int32_t activation_max) {
  MicroInterpreterGraph* graph = nullptr;
  int subgraph_index = 0;
  if (!GetCurrentGraph(context, &graph, &subgraph_index)) {
    return false;
  }

  MinimumFusionRecord* record =
      FindFusionRecord(graph, subgraph_index, source_tensor_index);
  if (record == nullptr) {
    record = AllocateFusionRecord();
  }
  if (record == nullptr) {
    return false;
  }

  record->valid = true;
  record->produced = false;
  record->graph_id = graph;
  record->subgraph_index = subgraph_index;
  record->source_tensor_index = source_tensor_index;
  record->output_tensor_index = output_tensor_index;
  record->activation_max = activation_max;
  return true;
}

bool ConsumeFusedOutput(TfLiteContext* context, int source_tensor_index,
                        int output_tensor_index, bool* direct_output) {
  MicroInterpreterGraph* graph = nullptr;
  int subgraph_index = 0;
  if (!GetCurrentGraph(context, &graph, &subgraph_index)) {
    return false;
  }
  MinimumFusionRecord* record =
      FindFusionRecord(graph, subgraph_index, source_tensor_index);
  if (record == nullptr || !record->produced ||
      record->output_tensor_index != output_tensor_index) {
    return false;
  }
  if (direct_output != nullptr) {
    *direct_output = record->direct_output;
  }
  record->produced = false;
  return true;
}

bool SupportsFastBroadcast(const TfLiteTensor* input1,
                           const TfLiteTensor* input2,
                           const TfLiteTensor* output,
                           const MinimumKernelData& data) {
  const bool input1_matches_output = SameShape(input1, output);
  const bool input2_matches_output = SameShape(input2, output);
  return (input1_matches_output && input2_matches_output) ||
         (input1_matches_output && data.input2_elements == 1) ||
         (data.input1_elements == 1 && input2_matches_output);
}

bool TryRegisterFusedMinimum(TfLiteContext* context, const TfLiteNode* node,
                             const TfLiteTensor* input1,
                             const TfLiteTensor* input2,
                             const TfLiteTensor* output,
                             const MinimumKernelData& data,
                             int* source_tensor_index,
                             int32_t* activation_max) {
  if (!data.can_use_quantized || node == nullptr || node->inputs == nullptr ||
      node->outputs == nullptr || node->inputs->size < 2 ||
      node->outputs->size < 1) {
    return false;
  }

  int source_input_index = -1;
  const TfLiteTensor* scalar = nullptr;
  if (data.input1_elements == data.output_elements &&
      data.input2_elements == 1 && SameShape(input1, output)) {
    source_input_index = kMinimumInputTensor1;
    scalar = input2;
  } else if (data.input1_elements == 1 &&
             data.input2_elements == data.output_elements &&
             SameShape(input2, output)) {
    source_input_index = kMinimumInputTensor2;
    scalar = input1;
  }

  if (source_input_index < 0 || scalar == nullptr ||
      scalar->data.int8 == nullptr) {
    return false;
  }

  const int source_index = node->inputs->data[source_input_index];
  if (!TensorHasSingleFusableConsumer(context, source_index)) {
    return false;
  }

  const int output_index = node->outputs->data[kMinimumOutputTensor];
  const int32_t scalar_value = static_cast<int32_t>(scalar->data.int8[0]);
  if (!RegisterFusionRecord(context, source_index, output_index,
                            scalar_value)) {
    return false;
  }

  *source_tensor_index = source_index;
  *activation_max = scalar_value;
  return true;
}

int8_t MinimumInt8(int8_t lhs, int8_t rhs) { return lhs < rhs ? lhs : rhs; }

void MinimumInt8Quantized(const MinimumKernelData& data,
                          const int8_t* input1_data, const int8_t* input2_data,
                          int8_t* output_data) {
  if (data.input1_elements == data.output_elements &&
      data.input2_elements == 1) {
    const int8_t scalar = input2_data[0];
    for (int i = 0; i < data.output_elements; ++i) {
      output_data[i] = MinimumInt8(input1_data[i], scalar);
    }
    return;
  }

  if (data.input1_elements == 1 &&
      data.input2_elements == data.output_elements) {
    const int8_t scalar = input1_data[0];
    for (int i = 0; i < data.output_elements; ++i) {
      output_data[i] = MinimumInt8(scalar, input2_data[i]);
    }
    return;
  }

  for (int i = 0; i < data.output_elements; ++i) {
    output_data[i] = MinimumInt8(input1_data[i], input2_data[i]);
  }
}

void* MinimumInit(TfLiteContext* context, const char*, size_t) {
  TFLITE_DCHECK(context->AllocatePersistentBuffer != nullptr);
  auto* buffer = static_cast<MinimumKernelData*>(
      context->AllocatePersistentBuffer(context, sizeof(MinimumKernelData)));
  if (buffer != nullptr) {
    std::memset(buffer, 0, sizeof(MinimumKernelData));
  }
  return buffer;
}

TfLiteStatus MinimumPrepare(TfLiteContext* context, TfLiteNode* node) {
  MicroContext* micro_context = GetMicroContext(context);
  TF_LITE_ENSURE(context, node->user_data != nullptr);
  auto* data = static_cast<MinimumKernelData*>(node->user_data);

  TfLiteTensor* input1 =
      micro_context->AllocateTempInputTensor(node, kMinimumInputTensor1);
  TF_LITE_ENSURE(context, input1 != nullptr);
  TfLiteTensor* input2 =
      micro_context->AllocateTempInputTensor(node, kMinimumInputTensor2);
  TF_LITE_ENSURE(context, input2 != nullptr);
  TfLiteTensor* output =
      micro_context->AllocateTempOutputTensor(node, kMinimumOutputTensor);
  TF_LITE_ENSURE(context, output != nullptr);

  const bool supported_types = input1->type == kTfLiteInt8 &&
                               input2->type == kTfLiteInt8 &&
                               output->type == kTfLiteInt8;
  data->input1_elements = ElementCount(input1->dims);
  data->input2_elements = ElementCount(input2->dims);
  data->output_elements = ElementCount(output->dims);
  const bool same_quant =
      SameQuantization(input1, input2) && SameQuantization(input1, output);
  data->source_tensor_index = -1;
  data->output_tensor_index =
      node->outputs != nullptr && node->outputs->size > kMinimumOutputTensor
          ? node->outputs->data[kMinimumOutputTensor]
          : -1;
  data->can_use_reference =
      supported_types && data->input1_elements > 0 &&
      data->input2_elements > 0 && data->output_elements > 0 &&
      SupportsFastBroadcast(input1, input2, output, *data);
  data->can_use_quantized = data->can_use_reference && same_quant;
  int32_t fused_activation_max = 0;
  data->can_use_fused = TryRegisterFusedMinimum(
      context, node, input1, input2, output, *data, &data->source_tensor_index,
      &fused_activation_max);

  micro_context->DeallocateTempTfLiteTensor(input1);
  micro_context->DeallocateTempTfLiteTensor(input2);
  micro_context->DeallocateTempTfLiteTensor(output);
  return kTfLiteOk;
}

TfLiteStatus MinimumEval(TfLiteContext* context, TfLiteNode* node) {
  const auto* data = static_cast<const MinimumKernelData*>(node->user_data);
  TF_LITE_ENSURE(context, data != nullptr);

  if (data->can_use_fused) {
    const uint64_t profile_start = LunaReadCycle();
    bool direct_output = false;
    if (ConsumeFusedOutput(context, data->source_tensor_index,
                           data->output_tensor_index, &direct_output)) {
      if (!direct_output) {
        const TfLiteEvalTensor* source =
            GetMicroContext(context)->GetEvalTensor(data->source_tensor_index);
        TfLiteEvalTensor* output =
            tflite::micro::GetEvalOutput(context, node, kMinimumOutputTensor);
        TF_LITE_ENSURE(context, source != nullptr);
        TF_LITE_ENSURE(context, output != nullptr);
        const int8_t* source_data =
            tflite::micro::GetTensorData<int8_t>(source);
        int8_t* output_data = tflite::micro::GetTensorData<int8_t>(output);
        TF_LITE_ENSURE(context, source_data != nullptr);
        TF_LITE_ENSURE(context, output_data != nullptr);
        if (source_data != output_data) {
          std::memmove(output_data, source_data, data->output_elements);
        }
      }
      AddLunaKernelProfileSample(&g_fused_profile,
                                 LunaReadCycle() - profile_start);
      ++g_fused_eval_count;
      return kTfLiteOk;
    }
  }

  const TfLiteEvalTensor* input1 =
      tflite::micro::GetEvalInput(context, node, kMinimumInputTensor1);
  const TfLiteEvalTensor* input2 =
      tflite::micro::GetEvalInput(context, node, kMinimumInputTensor2);
  TfLiteEvalTensor* output =
      tflite::micro::GetEvalOutput(context, node, kMinimumOutputTensor);
  TF_LITE_ENSURE(context, input1 != nullptr);
  TF_LITE_ENSURE(context, input2 != nullptr);
  TF_LITE_ENSURE(context, output != nullptr);

  if (data->can_use_quantized) {
    const uint64_t profile_start = LunaReadCycle();
    MinimumInt8Quantized(*data, tflite::micro::GetTensorData<int8_t>(input1),
                         tflite::micro::GetTensorData<int8_t>(input2),
                         tflite::micro::GetTensorData<int8_t>(output));
    AddLunaKernelProfileSample(&g_quantized_profile,
                               LunaReadCycle() - profile_start);
    ++g_quantized_eval_count;
    return kTfLiteOk;
  }

  if (!data->can_use_reference) {
    MicroPrintf("LUNA minimum_int8 unsupported tensor shape or type.");
    return kTfLiteError;
  }

  const uint64_t profile_start = LunaReadCycle();
  MinimumInt8Quantized(*data, tflite::micro::GetTensorData<int8_t>(input1),
                       tflite::micro::GetTensorData<int8_t>(input2),
                       tflite::micro::GetTensorData<int8_t>(output));
  AddLunaKernelProfileSample(&g_fallback_profile,
                             LunaReadCycle() - profile_start);
  ++g_fallback_eval_count;
  return kTfLiteOk;
}

}  // namespace

TFLMRegistration Register_MINIMUM_INT8() {
  return tflite::micro::RegisterOp(MinimumInit, MinimumPrepare, MinimumEval);
}

void ResetMinimumInt8KernelStats() {
  g_quantized_eval_count = 0;
  g_fallback_eval_count = 0;
  g_fused_eval_count = 0;
  ResetLunaKernelProfileStats(&g_quantized_profile);
  ResetLunaKernelProfileStats(&g_fallback_profile);
  ResetLunaKernelProfileStats(&g_fused_profile);
  for (int i = 0; i < kMaxMinimumFusionRecords; ++i) {
    g_fusion_records[i].produced = false;
  }
}

int MinimumInt8QuantizedEvalCount() { return g_quantized_eval_count; }

int MinimumInt8FallbackEvalCount() { return g_fallback_eval_count; }

int MinimumInt8FusedEvalCount() { return g_fused_eval_count; }

LunaKernelProfileStats MinimumInt8QuantizedProfile() {
  return g_quantized_profile;
}

LunaKernelProfileStats MinimumInt8FallbackProfile() {
  return g_fallback_profile;
}

LunaKernelProfileStats MinimumInt8FusedProfile() { return g_fused_profile; }

bool FindMinimumInt8FusedOutput(TfLiteContext* context, int source_tensor_index,
                                MinimumInt8FusionInfo* info) {
  MicroInterpreterGraph* graph = nullptr;
  int subgraph_index = 0;
  if (info == nullptr || !GetCurrentGraph(context, &graph, &subgraph_index)) {
    return false;
  }

  MinimumFusionRecord* record =
      FindFusionRecord(graph, subgraph_index, source_tensor_index);
  if (record == nullptr) {
    return false;
  }

  info->output_tensor_index = record->output_tensor_index;
  info->activation_max = record->activation_max;
  return true;
}

void MarkMinimumInt8FusedOutputProduced(TfLiteContext* context,
                                        int source_tensor_index,
                                        bool direct_output) {
  MicroInterpreterGraph* graph = nullptr;
  int subgraph_index = 0;
  if (!GetCurrentGraph(context, &graph, &subgraph_index)) {
    return;
  }

  MinimumFusionRecord* record =
      FindFusionRecord(graph, subgraph_index, source_tensor_index);
  if (record != nullptr) {
    record->produced = true;
    record->direct_output = direct_output;
  }
}

}  // namespace luna
}  // namespace tflite
