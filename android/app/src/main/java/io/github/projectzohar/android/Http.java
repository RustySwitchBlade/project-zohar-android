package io.github.projectzohar.android;

import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * The requests of the native code over HTTPS (app/android_http.h): the check for a new release and the
 * achievements. It keeps nothing: no cookies and no answers. An address can hold a user's name and token, so the
 * log names the host only.
 */
final class Http {
    private static final int WAIT_MS = 10000;
    /** The requests that somebody waits for. */
    private static final List<Job> sJobs = new ArrayList<>();

    private Http() {
    }

    /**
     * One request, on a thread of its own. So the one that waits for it can leave at once when it is cancelled:
     * the system may be looking up the server's name then, which nothing interrupts.
     */
    private static final class Job extends Thread {
        private final String mAddress, mType, mAgent;
        private final byte[] mPost; // a copy: the caller's is wiped as soon as it stops waiting
        private final int mMost;
        private HttpURLConnection mConnection;
        private boolean mOver;
        private byte[] mAnswer;

        Job(String address, byte[] post, String type, String agent, int most) {
            super("http");
            setDaemon(true);
            mAddress = address;
            mPost = post.clone();
            mType = type;
            mAgent = agent;
            mMost = most;
        }

        /** The answer, a failure (null) or the cancel (null): the first one counts. */
        private synchronized void end(byte[] answer) {
            if (mOver)
                return;
            mOver = true;
            mAnswer = answer;
            notifyAll();
        }

        /** False once it was cancelled: nothing is sent then. */
        private synchronized boolean goesOn(HttpURLConnection connection) {
            mConnection = connection;
            return !mOver;
        }

        synchronized byte[] waitForEnd() {
            boolean interrupted = false;
            while (!mOver) {
                try {
                    wait();
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            if (interrupted)
                Thread.currentThread().interrupt();
            return mAnswer;
        }

        void cancel() {
            final HttpURLConnection connection;
            synchronized (this) {
                end(null);
                connection = mConnection;
            }
            if (connection != null)
                connection.disconnect();
        }

        @Override
        public void run() {
            byte[] answer = null;
            try {
                answer = exchange();
            } catch (IOException | RuntimeException e) {
                Log.i("zohar", "no answer from " + host() + ": " + e.getClass().getSimpleName());
            } finally {
                end(answer);
                Arrays.fill(mPost, (byte) 0);
            }
        }

        private String host() {
            try {
                return new URL(mAddress).getHost();
            } catch (IOException e) {
                return "?";
            }
        }

        private byte[] exchange() throws IOException {
            final URL url = new URL(mAddress);
            if (!"https".equals(url.getProtocol()))
                return null;
            final HttpURLConnection connection = (HttpURLConnection) url.openConnection();
            try {
                connection.setConnectTimeout(WAIT_MS);
                connection.setReadTimeout(3 * WAIT_MS);
                connection.setUseCaches(false);
                connection.setRequestProperty("User-Agent", mAgent);
                if (mPost.length > 0) {
                    // Not in the mode that streams the body: that one throws where the server answers that a
                    // password is wrong (401), and the answer would be lost.
                    connection.setDoOutput(true);
                    connection.setRequestProperty("Content-Type", mType.isEmpty() ? "application/x-www-form-urlencoded" : mType);
                }
                if (!goesOn(connection))
                    return null;
                if (mPost.length > 0) {
                    try (OutputStream out = connection.getOutputStream()) {
                        if (!goesOn(connection))
                            return null;
                        out.write(mPost);
                    }
                }
                final int status = connection.getResponseCode();
                final ByteArrayOutputStream answer = new ByteArrayOutputStream();
                answer.write(status >> 8);
                answer.write(status);
                // The system follows a redirect to another https:// address by itself, and none to http://.
                try (InputStream in = status >= 400 ? connection.getErrorStream() : connection.getInputStream()) {
                    final byte[] part = new byte[16384];
                    int n;
                    while (in != null && (n = in.read(part)) > 0) {
                        answer.write(part, 0, n);
                        if (answer.size() - 2 > mMost)
                            return null;
                    }
                }
                return answer.toByteArray();
            } finally {
                connection.disconnect();
            }
        }
    }

    /** The status in two bytes and the answer's body, or null when no whole answer came. */
    static byte[] send(String address, byte[] post, String type, String agent, int most) {
        final Job job = new Job(address, post, type, agent, most);
        synchronized (sJobs) {
            sJobs.add(job);
        }
        try {
            job.start();
            return job.waitForEnd();
        } finally {
            synchronized (sJobs) {
                sJobs.remove(job);
            }
        }
    }

    /** Ends the requests with this User-Agent that somebody waits for now. */
    static void cancel(String agent) {
        final List<Job> ending = new ArrayList<>();
        synchronized (sJobs) {
            for (Job job : sJobs) {
                if (job.mAgent.equals(agent))
                    ending.add(job);
            }
        }
        for (Job job : ending)
            job.cancel();
    }
}
