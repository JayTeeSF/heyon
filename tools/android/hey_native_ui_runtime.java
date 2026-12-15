package HEY_JAVA_PACKAGE;

import android.app.Activity;
import android.os.Bundle;
import android.text.InputType;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import java.util.ArrayDeque;
import java.util.Deque;
import org.json.JSONArray;
import org.json.JSONObject;

public final class MainActivity extends Activity {
  static { System.loadLibrary("hey_android_demo"); }

  private static native String nativeManifest();
  private static native long nativeAction(long actionId);

  private JSONObject manifest;
  private final Deque<String> navigation = new ArrayDeque<>();
  private LinearLayout content;

  private int dp(int value) {
    return (int)(value * getResources().getDisplayMetrics().density);
  }

  private TextView label(String text, float size) {
    TextView view = new TextView(this);
    view.setText(text);
    view.setTextSize(size);
    view.setPadding(0, dp(8), 0, dp(8));
    return view;
  }

  private JSONObject screenFor(String identifier) {
    JSONArray screens = manifest.optJSONArray("screens");
    if (screens == null) return new JSONObject();
    for (int index = 0; index < screens.length(); index += 1) {
      JSONObject screen = screens.optJSONObject(index);
      if (screen != null && identifier.equals(screen.optString("id"))) return screen;
    }
    return new JSONObject();
  }

  private void runAction(long actionId, TextView receipt) {
    long value = nativeAction(actionId);
    String message = "Native Hey action receipt: " + value;
    if (receipt != null) receipt.setText(message);
    Toast.makeText(this, message, Toast.LENGTH_SHORT).show();
    Log.i("HeyNative", "HEY_ANDROID_ACTION id=" + actionId + " receipt=" + value);
  }

  private Button actionButton(String title, String identifier) {
    Button button = new Button(this);
    button.setText(title);
    button.setContentDescription(identifier);
    button.setAllCaps(false);
    return button;
  }

  private void renderList(JSONObject screen) {
    String header = screen.optString("header", "");
    if (!header.isEmpty()) content.addView(label(header, 16.0f));
    JSONArray items = screen.optJSONArray("items");
    if (items == null) return;
    for (int index = 0; index < items.length(); index += 1) {
      JSONObject item = items.optJSONObject(index);
      if (item == null) continue;
      LinearLayout card = new LinearLayout(this);
      card.setOrientation(LinearLayout.VERTICAL);
      card.setPadding(dp(12), dp(8), dp(12), dp(8));
      Button button = actionButton(item.optString("title", "Continue"), item.optString("id", "item-" + index));
      String subtitle = item.optString("subtitle", "");
      if (!subtitle.isEmpty()) card.addView(label(subtitle, 14.0f));
      String destination = item.optString("destination", "");
      long actionId = item.optLong("action", 0);
      if (!destination.isEmpty()) {
        button.setOnClickListener((View ignored) -> {
          navigation.push(destination);
          renderScreen(destination);
        });
      } else {
        button.setOnClickListener((View ignored) -> runAction(actionId, null));
      }
      card.addView(button, 0);
      content.addView(card);
    }
  }

  private void renderForm(JSONObject screen) {
    JSONArray fields = screen.optJSONArray("fields");
    if (fields != null) {
      for (int index = 0; index < fields.length(); index += 1) {
        JSONObject field = fields.optJSONObject(index);
        if (field == null) continue;
        String identifier = field.optString("id", "field-" + index);
        content.addView(label(field.optString("label", identifier), 14.0f));
        EditText input = new EditText(this);
        input.setHint(field.optString("placeholder", ""));
        input.setContentDescription(identifier);
        input.setSingleLine(true);
        if ("secure".equals(field.optString("kind", "text"))) {
          input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        } else {
          input.setInputType(InputType.TYPE_CLASS_TEXT);
        }
        content.addView(input);
      }
    }
    JSONObject primary = screen.optJSONObject("primary");
    if (primary != null) {
      Button button = actionButton(primary.optString("title", "Continue"), primary.optString("id", "primary"));
      long actionId = primary.optLong("action", 0);
      TextView receipt = label("", 14.0f);
      button.setOnClickListener((View ignored) -> runAction(actionId, receipt));
      content.addView(button);
      content.addView(receipt);
    }
    String footer = screen.optString("footer", "");
    if (!footer.isEmpty()) content.addView(label(footer, 13.0f));
  }

  private void renderScreen(String identifier) {
    JSONObject screen = screenFor(identifier);
    content.removeAllViews();

    if (navigation.size() > 1) {
      Button back = actionButton("Back", "native-back");
      back.setOnClickListener((View ignored) -> {
        navigation.pop();
        renderScreen(navigation.peek());
      });
      content.addView(back);
    }

    content.addView(label(screen.optString("title", manifest.optString("title", "Hey Native Android")), 28.0f));
    if ("form".equals(screen.optString("type", "list"))) renderForm(screen);
    else renderList(screen);
  }

  @Override protected void onCreate(Bundle state) {
    super.onCreate(state);
    try {
      manifest = new JSONObject(nativeManifest());
      ScrollView scroll = new ScrollView(this);
      content = new LinearLayout(this);
      content.setOrientation(LinearLayout.VERTICAL);
      content.setGravity(Gravity.CENTER_HORIZONTAL);
      content.setPadding(dp(20), dp(20), dp(20), dp(20));
      scroll.addView(content);
      setContentView(scroll);

      JSONArray screens = manifest.optJSONArray("screens");
      String first = screens != null && screens.length() > 0
        ? screens.optJSONObject(0).optString("id", "home")
        : "home";
      navigation.push(first);
      renderScreen(first);
      Log.i("HeyNative", "HEY_ANDROID_READY ordinary_hey_source=true native_view_stack=true");
    } catch (Exception error) {
      TextView failure = label("Hey manifest error: " + error.getMessage(), 18.0f);
      setContentView(failure);
      Log.e("HeyNative", "manifest failure", error);
    }
  }
}
