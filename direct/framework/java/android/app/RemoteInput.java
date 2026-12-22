package android.app;

import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/**
 * Describes user input requested by a notification action. Results travel in
 * a Bundle extra of the action's intent.
 */
public final class RemoteInput implements Parcelable {
    public static final String RESULTS_CLIP_LABEL = "android.remoteinput.results";
    public static final String EXTRA_RESULTS_DATA = "android.remoteinput.resultsData";
    private static final String EXTRA_DATA_PREFIX = "android.remoteinput.dataTypeResultsData";
    private static final String EXTRA_RESULTS_SOURCE = "android.remoteinput.resultsSource";

    public static final int SOURCE_FREE_FORM_INPUT = 0;
    public static final int SOURCE_CHOICE = 1;

    public static final int EDIT_CHOICES_BEFORE_SENDING_AUTO = 0;
    public static final int EDIT_CHOICES_BEFORE_SENDING_DISABLED = 1;
    public static final int EDIT_CHOICES_BEFORE_SENDING_ENABLED = 2;

    public static final Parcelable.Creator<RemoteInput> CREATOR = new Parcelable.Creator<RemoteInput>() {
        public RemoteInput createFromParcel(Parcel in) {
            String key = in.readString();
            CharSequence label = in.readCharSequence();
            int n = in.readInt();
            CharSequence[] choices = null;
            if (n >= 0) {
                choices = new CharSequence[n];
                for (int i = 0; i < n; i++) choices[i] = in.readCharSequence();
            }
            boolean freeForm = in.readBoolean();
            int edit = in.readInt();
            Bundle extras = in.readBundle();
            String[] types = in.createStringArray();
            HashSet<String> set = new HashSet<String>();
            if (types != null) for (String t : types) set.add(t);
            return new RemoteInput(key, label, choices, freeForm, edit, extras, set);
        }

        public RemoteInput[] newArray(int size) {
            return new RemoteInput[size];
        }
    };

    private final String mResultKey;
    private final CharSequence mLabel;
    private final CharSequence[] mChoices;
    private final boolean mAllowFreeFormInput;
    private final int mEditChoicesBeforeSending;
    private final Bundle mExtras;
    private final Set<String> mAllowedDataTypes;

    private RemoteInput(String resultKey, CharSequence label, CharSequence[] choices, boolean allowFreeFormInput,
            int editChoicesBeforeSending, Bundle extras, Set<String> allowedDataTypes) {
        mResultKey = resultKey;
        mLabel = label;
        mChoices = choices;
        mAllowFreeFormInput = allowFreeFormInput;
        mEditChoicesBeforeSending = editChoicesBeforeSending;
        mExtras = extras != null ? extras : new Bundle();
        mAllowedDataTypes = allowedDataTypes;
    }

    public String getResultKey() {
        return mResultKey;
    }

    public CharSequence getLabel() {
        return mLabel;
    }

    public CharSequence[] getChoices() {
        return mChoices;
    }

    public Set<String> getAllowedDataTypes() {
        return mAllowedDataTypes;
    }

    public boolean isDataOnly() {
        return !mAllowFreeFormInput && (mChoices == null || mChoices.length == 0) && !mAllowedDataTypes.isEmpty();
    }

    public boolean getAllowFreeFormInput() {
        return mAllowFreeFormInput;
    }

    public int getEditChoicesBeforeSending() {
        return mEditChoicesBeforeSending;
    }

    public Bundle getExtras() {
        return mExtras;
    }

    private static Bundle results(Intent intent, boolean create) {
        Bundle b = intent.getBundleExtra(RESULTS_CLIP_LABEL);
        if (b == null && create) {
            b = new Bundle();
            intent.putExtra(RESULTS_CLIP_LABEL, b);
        }
        return b;
    }

    public static Bundle getResultsFromIntent(Intent intent) {
        Bundle all = results(intent, false);
        return all != null ? all.getBundle(EXTRA_RESULTS_DATA) : null;
    }

    public static Map<String, Uri> getDataResultsFromIntent(Intent intent, String remoteInputResultKey) {
        Bundle all = results(intent, false);
        Bundle data = all != null ? all.getBundle(EXTRA_DATA_PREFIX + remoteInputResultKey) : null;
        if (data == null) return null;
        HashMap<String, Uri> out = new HashMap<String, Uri>();
        for (String type : data.keySet()) {
            String uri = data.getString(type);
            if (uri != null) out.put(type, Uri.parse(uri));
        }
        return out.isEmpty() ? null : out;
    }

    public static void addResultsToIntent(RemoteInput[] remoteInputs, Intent intent, Bundle results) {
        Bundle all = results(intent, true);
        Bundle data = all.getBundle(EXTRA_RESULTS_DATA);
        if (data == null) data = new Bundle();
        for (RemoteInput r : remoteInputs) {
            Object v = results.get(r.getResultKey());
            if (v instanceof CharSequence) data.putCharSequence(r.getResultKey(), (CharSequence) v);
        }
        all.putBundle(EXTRA_RESULTS_DATA, data);
        intent.putExtra(RESULTS_CLIP_LABEL, all);
    }

    public static void addDataResultToIntent(RemoteInput remoteInput, Intent intent, Map<String, Uri> results) {
        Bundle all = results(intent, true);
        String key = EXTRA_DATA_PREFIX + remoteInput.getResultKey();
        Bundle data = all.getBundle(key);
        if (data == null) data = new Bundle();
        for (Map.Entry<String, Uri> e : results.entrySet()) {
            if (e.getValue() != null) data.putString(e.getKey(), e.getValue().toString());
        }
        all.putBundle(key, data);
        intent.putExtra(RESULTS_CLIP_LABEL, all);
    }

    public static void setResultsSource(Intent intent, int source) {
        Bundle all = results(intent, true);
        all.putInt(EXTRA_RESULTS_SOURCE, source);
        intent.putExtra(RESULTS_CLIP_LABEL, all);
    }

    public static int getResultsSource(Intent intent) {
        Bundle all = results(intent, false);
        return all != null ? all.getInt(EXTRA_RESULTS_SOURCE, SOURCE_FREE_FORM_INPUT) : SOURCE_FREE_FORM_INPUT;
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel out, int flags) {
        out.writeString(mResultKey);
        out.writeCharSequence(mLabel);
        if (mChoices == null) {
            out.writeInt(-1);
        } else {
            out.writeInt(mChoices.length);
            for (CharSequence c : mChoices) out.writeCharSequence(c);
        }
        out.writeBoolean(mAllowFreeFormInput);
        out.writeInt(mEditChoicesBeforeSending);
        out.writeBundle(mExtras);
        out.writeStringArray(mAllowedDataTypes.toArray(new String[0]));
    }

    public static final class Builder {
        private final String mResultKey;
        private final HashSet<String> mAllowedDataTypes = new HashSet<String>();
        private final Bundle mExtras = new Bundle();
        private CharSequence mLabel;
        private CharSequence[] mChoices;
        private boolean mAllowFreeFormTextInput = true;
        private int mEditChoicesBeforeSending = EDIT_CHOICES_BEFORE_SENDING_AUTO;

        public Builder(String resultKey) {
            if (resultKey == null) throw new IllegalArgumentException("Result key can't be null");
            mResultKey = resultKey;
        }

        public Builder setLabel(CharSequence label) {
            mLabel = label;
            return this;
        }

        public Builder setChoices(CharSequence[] choices) {
            mChoices = choices != null ? choices.clone() : null;
            return this;
        }

        public Builder setAllowDataType(String mimeType, boolean doAllow) {
            if (doAllow) {
                mAllowedDataTypes.add(mimeType);
            } else {
                mAllowedDataTypes.remove(mimeType);
            }
            return this;
        }

        public Builder setAllowFreeFormInput(boolean allowFreeFormTextInput) {
            mAllowFreeFormTextInput = allowFreeFormTextInput;
            return this;
        }

        public Builder setEditChoicesBeforeSending(int editChoicesBeforeSending) {
            mEditChoicesBeforeSending = editChoicesBeforeSending;
            return this;
        }

        public Builder addExtras(Bundle extras) {
            if (extras != null) mExtras.putAll(extras);
            return this;
        }

        public Bundle getExtras() {
            return mExtras;
        }

        public RemoteInput build() {
            if (mEditChoicesBeforeSending == EDIT_CHOICES_BEFORE_SENDING_ENABLED && !mAllowFreeFormTextInput) {
                throw new IllegalArgumentException(
                        "setEditChoicesBeforeSending requires setAllowFreeFormInput");
            }
            return new RemoteInput(mResultKey, mLabel, mChoices, mAllowFreeFormTextInput, mEditChoicesBeforeSending,
                    mExtras, new HashSet<String>(mAllowedDataTypes));
        }
    }
}
