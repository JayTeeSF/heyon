# Neural networks and Transformer reference implementations

Jayotee's initial machine-learning modules are executable, immutable reference
implementations. They prove that ordinary Jayotee can express forward passes,
backpropagation, self-attention, residual connections, normalization, and
feed-forward layers without classes or hidden mutable tensors.

They are not yet a production tensor library. The current implementations favor
clarity and cross-lane correctness over batching, SIMD, GPU kernels, automatic
differentiation, or large-model memory efficiency.

## NeuralNetwork

`NeuralNetwork` implements a two-layer dense network:

```text
input
  -> dense hidden layer
  -> ReLU
  -> dense output layer
  -> linear output
```

Training uses mean squared error (MSE) and full backpropagation for one sample at a
time.

### Construct deterministic parameters

```jayotee
import 'stdlib:NeuralNetwork'

let network = NeuralNetwork.new(
  2,    # input size
  4,    # hidden size
  1,    # output size
  0.05  # deterministic initialization scale
)
```

`new` intentionally uses deterministic small weights so examples and specs are
reproducible. Applications may supply explicit parameters:

```jayotee
let network = NeuralNetwork.from_parameters(
  [[1.0]], # hidden weights
  [0.0],   # hidden biases
  [[1.0]], # output weights
  [0.0]    # output biases
)
```

### Forward pass

```jayotee
let pass = NeuralNetwork.forward(network, [2.0])

says pass.hidden_z.to_json
says pass.hidden.to_json
says pass.output.to_json
```

`predict` returns only the output vector.

### Mean-squared error

```jayotee
let loss = NeuralNetwork.mean_squared_error(
  NeuralNetwork.predict(network, [2.0]),
  [0.0]
)
```

For output vector `y` and target `t`, the loss is the average of
`(y[i] - t[i])^2`.

### Backpropagation

```jayotee
let step = NeuralNetwork.backpropagate(
  network,
  [2.0], # input
  [0.0], # target
  0.01   # learning rate
)

let updated = step.network
says step.loss
says step.gradients.output_weights.to_json
```

The operation returns a new network. The original weights and biases are not
mutated. Gradients include:

```text
hidden_weights
hidden_biases
output_weights
output_biases
```

The implementation applies the chain rule through the output loss, output dense
layer, ReLU derivative, and hidden dense layer.

### Training loop

```jayotee
let trained = NeuralNetwork.train(network, [
  {input: [1.0], target: [2.0]},
  {input: [2.0], target: [4.0]}
], 20, 0.01)

says trained.history.to_json
```

`history` stores average epoch loss. The training loop remains deterministic and
sequential; parallel mini-batches belong in a later tensor/training layer.

## Transformer

`Transformer` implements one immutable single-head encoder block:

```text
input tokens
  -> Q/K/V projections
  -> scaled dot-product attention
  -> optional causal mask
  -> softmax
  -> value aggregation
  -> output projection
  -> residual + layer normalization
  -> ReLU feed-forward network
  -> residual + layer normalization
```

### Token matrix

Rows are token vectors and columns are model dimensions:

```jayotee
import 'stdlib:Matrix'
import 'stdlib:Transformer'

let tokens = Matrix.from_rows([
  [1.0, 0.0],
  [0.0, 1.0],
  [1.0, 1.0]
])
```

### Deterministic block parameters

```jayotee
let block = Transformer.new(
  2,    # model dimension
  3,    # feed-forward hidden dimension
  0.05  # deterministic initialization scale
)
```

The parameter record contains query, key, value, attention-output,
feed-forward-in, and feed-forward-out matrices plus biases.

### Causal attention

```jayotee
let weights = Transformer.attention_weights(tokens, block, true)
let attended = Transformer.self_attention(tokens, block, true)
```

With `causal: true`, token row `i` cannot attend to a later row `j > i`.
The implementation subtracts the row maximum before its ordinary-Jayotee exponential
series, then normalizes unmasked weights.

### Complete block

```jayotee
let output = Transformer.block(tokens, block, true)

says Matrix.shape(output).to_json
```

The output shape matches the token matrix shape.

### Position embeddings

Position information remains explicit:

```jayotee
let positioned = Transformer.add_position_embeddings(tokens, positions)
```

Callers may provide learned, sinusoidal, rotary-prepared, or application-specific
position vectors. The initial module does not pretend that one position scheme
is universally authoritative.

## Numerical scope

The Transformer reference module implements square root and exponential
approximations in ordinary Jayotee so the architecture is executable before a
specialized math/tensor runtime exists.

That choice is appropriate for small deterministic examples. Production work
still needs measured decisions for:

- stable native `exp`, `sqrt`, and reduction primitives;
- contiguous tensor storage and shape validation;
- batched matrix multiplication;
- multi-head attention;
- dropout and training/inference modes;
- automatic differentiation or generated backward graphs;
- optimizer state such as SGD momentum or Adam;
- mixed precision, SIMD, accelerator, and distributed execution;
- tokenizer/model serialization; and
- bounded-memory attention variants.

These are explicit future layers, not hidden claims of the current module.

## Complete examples

- `examples/neural_network_backpropagation.jyt`
- `examples/transformer_attention_block.jyt`

Matching integrated language specs:

- `specs/language/1342_neural_network_backpropagation.jyt`
- `specs/language/1343_transformer_attention_block.jyt`

The neural-network spec proves a backpropagation step lowers loss and that a
short training run records decreasing loss. The Transformer spec proves causal
masking and output shape under `jayotee test`.

## Verification

```sh
./bin/jayotee test specs/language/1342_neural_network_backpropagation.jyt
./bin/jayotee test specs/language/1343_transformer_attention_block.jyt
```

Both specs compile and run natively through the single `MIR-SSA -> LLVM` pipeline.
